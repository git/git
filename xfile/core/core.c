#include "git-compat-util.h"
#include "abspath.h"
#include "dir.h"
#include "gettext.h"
#include "lockfile.h"
#include "path.h"
#include "repository.h"
#include "strbuf.h"
#include "xfile/core/core-internal.h"
#include "xfile/protect/validate.h"
#include "xfile/vault/parts.h"
#include "xfile/identity/identity.h"
#include "xfile/protect/registry.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/vault/xfvault.h"
#include <sys/file.h>

const char *xfile_status_message(int status)
{
	switch (status) {
	case XFILE_OK:
		return _("ok");
	case XFILE_FAILED:
		return _("operation failed");
	case XFILE_INVALID:
		return _("invalid argument, use git xfile -h");
	case XFILE_CONFLICT:
		return _("working tree, tracked path, or local data conflicts with this operation");
	case XFILE_IDENTITY:
		return _("identity, unlock file, or paired workspace profile is unavailable");
	case XFILE_UNAVAILABLE:
		return _("no accessible authorized source");
	case XFILE_INTEGRITY:
		return _("authentication, protocol, or integrity failure");
	case XFILE_IO:
		return _("storage or I/O failure");
	case XFILE_AMBIGUOUS:
		return _("select one source or item explicitly");
	default:
		return _("operation interrupted");
	}
}

void xfile_ctx_free(struct xfile_ctx *ctx)
{
	if (!ctx)
		return;
	xv_store_close(ctx->storage);
	strbuf_release(&ctx->store);
	strbuf_release(&ctx->root);
	free(ctx);
}

const char *xfile_root(const struct xfile_ctx *ctx)
{
	return ctx->root.buf;
}

static int owned_dir(const char *path, int create, struct strbuf *err)
{
	struct stat st;
	if (lstat(path, &st) && errno == ENOENT && create) {
		if (mkdir(path, 0700) && errno != EEXIST)
			return XFILE_IO;
	}
	if (lstat(path, &st))
		return errno == ENOENT ? XFILE_UNAVAILABLE : XFILE_IO;
	if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
		strbuf_addf(err, _("XFile vault directory must be private and owned by the current user: %s"), path);
		return XFILE_IDENTITY;
	}
	return 0;
}

/* Address a worktree by its local absolute path; bind the network identity
 * separately using the locally imported project profile. */
static int open_store(struct xfile_ctx *state, int create, int legacy_local,
		      struct strbuf *err)
{
	struct repository *r = state->repo;
	struct strbuf *root = &state->root, *store = &state->store;
	unsigned char digest[32], instance[32];
	struct xf_sha256_ctx hash;
	int rc;
	size_t i;

	rc = xfile_device_paths(r, store);
	if (rc) {
		if (rc == XFILE_IDENTITY)
			strbuf_addstr(err, _("XFile device or vault paths are invalid, overlap the checkout, or conflict with the unlock backend"));
		return rc;
	}
	rc = xfile_prepare_device(r, legacy_local);
	if (rc) {
		if (rc == XFILE_IDENTITY)
			strbuf_addstr(err, _("cannot initialize or unlock this account's XFile device in this checkout; check its original state directory and unlock backend"));
		return rc;
	}
	if (create && safe_create_leading_directories_no_share(store->buf) < 0)
		return XFILE_IO;
	rc = owned_dir(store->buf, create, err);
	if (rc)
		return rc;
	strbuf_addstr(store, "/trees");
	rc = owned_dir(store->buf, create, err);
	if (rc)
		return rc;
	rc = xfile_local_record(r, "xfile-instance", create, NULL, instance);
	if (rc)
		return rc;
	xf_sha256_init(&hash);
	xf_sha256_update(&hash, instance, sizeof(instance));
	xf_sha256_update(&hash, root->buf, root->len);
	xf_sha256_final(&hash, digest);
	strbuf_addch(store, '/');
	for (i = 0; i < sizeof(digest); i++)
		strbuf_addf(store, "%02x", digest[i]);
	rc = owned_dir(store->buf, create, err);
	if (rc)
		return rc;
	rc = xv_store_open(&state->storage, store->buf, root->buf, xp_wrap);
	if (!rc)
		state->vault.storage = state->storage;
	if (rc == XFILE_IDENTITY)
		strbuf_addstr(err, _("cannot load the unlock material for this checkout's XFile vault"));
	return rc;
}

int xfile_ctx_open(struct repository *repo, int create, int legacy_local,
		   struct xfile_ctx **out, struct strbuf *err)
{
	struct xfile_ctx *ctx;

	*out = NULL;
	if (!repo || !repo->gitdir || !repo_get_work_tree(repo))
		return XFILE_INVALID;
	CALLOC_ARRAY(ctx, 1);
	ctx->repo = repo;
	ctx->err = err;
	ctx->create = create;
	ctx->legacy_local = legacy_local;
	strbuf_init(&ctx->store, 0);
	strbuf_init(&ctx->root, 0);
	if (!strbuf_realpath(&ctx->root, repo_get_work_tree(repo), 0)) {
		xfile_ctx_free(ctx);
		return XFILE_INVALID;
	}
	*out = ctx;
	return 0;
}

int xfile_ctx_prepare(struct xfile_ctx *ctx)
{
	if (!ctx->attempted) {
		ctx->open_status = open_store(ctx, ctx->create, ctx->legacy_local,
					      ctx->err);
		ctx->attempted = 1;
	}
	return ctx->open_status;
}

int xfile_parse_expiry(const char *text, uint64_t now, uint64_t *expires)
{
	char *end;
	uintmax_t n, mul;

	if (*text < '1' || *text > '9' || now > INT64_MAX)
		return XFILE_INVALID;
	errno = 0;
	n = strtoumax(text, &end, 10);
	if (errno || end == text || !*end || end[1] ||
	    (*end != 'h' && *end != 'd'))
		return XFILE_INVALID;
	mul = *end == 'd' ? 86400 : 3600;
	if (n > (INT64_MAX - now) / mul)
		return XFILE_INVALID;
	*expires = now + n * mul;
	return 0;
}

int xfile_item_expired(const struct xv_item *item, uint64_t now)
{
	return item->expires && now >= item->expires;
}

const char *xfile_item_state(const struct xv_item *item, uint64_t now)
{
	if (xfile_item_expired(item, now))
		return "expired";
	if (!item->received)
		return "published";
	return item->materialized ? "ready" : "sealed";
}

int xfile_list(struct xfile_ctx *ctx, xv_cb cb, void *data)
{
	int rc = xfile_ctx_prepare(ctx);

	if (rc == XFILE_UNAVAILABLE && !ctx->create)
		return 0;
	return rc ? rc : xv_list(&ctx->vault, NULL, cb, data);
}

int xfile_withdraw(struct xfile_ctx *ctx, const char *path,
		   struct xv_summary *summary)
{
	int rc = xfile_ctx_prepare(ctx);

	if (rc)
		return rc;
	if (path)
		return xv_del_report(&ctx->vault, path, summary);
	rc = xv_clean_report(&ctx->vault, summary);
	return rc ? rc : xv_gc_parts(&ctx->vault, 1);
}

int xfile_gc(struct xfile_ctx *ctx)
{
	int rc = xfile_ctx_prepare(ctx);

	if (!rc)
		rc = xv_gc(&ctx->vault);

	return rc ? rc : xv_gc_parts(&ctx->vault, 0);
}

int xfile_audit(struct xfile_ctx *ctx, xv_event_cb cb, void *data)
{
	unsigned char instance[32];
	int rc;

	/* A read-only audit on an unused checkout must not enroll a device. */
	rc = xfile_local_record(ctx->repo, "xfile-instance", 0, NULL, instance);
	if (!rc)
		rc = xfile_ctx_prepare(ctx);
	if (rc == XFILE_UNAVAILABLE)
		return XFILE_OK;
	return rc ? rc : xv_audit(&ctx->vault, cb, data);
}

static int publication_lock(struct repository *r)
{
	char *file = repo_git_path(r, "xfile-publication");
	struct stat st;
	int fd = open(file, O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
	free(file);
	if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
			st.st_uid != geteuid() || st.st_nlink != 1 || (st.st_mode & 077) ||
			flock(fd, LOCK_EX | LOCK_NB))) {
		close(fd);
		fd = -1;
	}
	return fd;
}

int xfile_add(struct xfile_ctx *ctx, const struct xfile_add_options *opts,
	      struct xv_summary *preview)
{
	struct repository *r = ctx->repo;
	struct lock_file lock = LOCK_INIT;
	const char *path = opts->path;
	unsigned char acl[XV_ACL][32], via[XV_ACL][32];
	struct stat st;
	int pubfd, rc;

	if (!path || !xfile_path_ok(path) || opts->recipients > XV_ACL ||
	    opts->delegates > XV_ACL || (opts->dry_run && !preview) ||
	    (opts->recipients && !opts->to) || (opts->delegates && !opts->via) ||
	    (opts->local_only && (opts->recipients || opts->delegates)))
		return XFILE_INVALID;
	/* Reject missing or unsupported inputs before touching credentials.
	 * Check again inside the index transaction before installing a rule. */
	if (lstat(path, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)))
		return XFILE_INVALID;
	rc = xfile_ctx_prepare(ctx);
	if (rc)
		return rc;
	rc = xfile_resolve_grants(r, xfile_root(ctx),
				  opts->to, opts->recipients, acl,
				  opts->via, opts->delegates, via);
	if (rc)
		return rc;
	rc = XFILE_CONFLICT;
	pubfd = publication_lock(r);
	if (pubfd < 0)
		return XFILE_CONFLICT;
	if (repo_hold_locked_index(r, &lock, 0) < 0)
		goto out;
	if (lstat(path, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) {
		rc = XFILE_INVALID;
		goto out;
	}
	if (xfile_tracked(r, path))
		goto out;
	rc = 0;
	if (!opts->dry_run)
		rc = xfile_install_rule(r, path, S_ISDIR(st.st_mode) ? 'd' : 'f');
	if (rc)
		goto out;

	/* Once the rule is visible, snapshotting need not hold the index. */
	rollback_lock_file(&lock);
	rc = xv_add_via(&ctx->vault, path, (const unsigned char (*)[32])acl,
			opts->recipients, opts->recipients || opts->local_only,
			opts->expires, opts->set_expiry, opts->dry_run,
			(const unsigned char (*)[32])via, opts->delegates,
			opts->delegates || opts->local_only);
	if (!rc && opts->dry_run)
		rc = xv_preview(&ctx->vault, path, preview);
out:
	rollback_lock_file(&lock);
	close(pubfd);
	return rc;
}

static int release_unregistered(const char *path, void *data)
{
	struct repository *repo = data;
	struct lock_file lock = LOCK_INIT;
	int rc;

	if (repo_hold_locked_index(repo, &lock, 0) < 0)
		return XFILE_CONFLICT;
	rc = xfile_release_rule(repo, path);
	rollback_lock_file(&lock);
	return rc;
}

int xfile_release(struct xfile_ctx *ctx, const char *path)
{
	int pubfd, rc = xfile_ctx_prepare(ctx);

	if (rc)
		return rc;
	pubfd = publication_lock(ctx->repo);
	if (pubfd < 0)
		return XFILE_CONFLICT;
	rc = xv_if_unused(&ctx->vault, path, release_unregistered, ctx->repo);
	close(pubfd);
	return rc;
}
