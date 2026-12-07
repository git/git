#include "builtin.h"
#include "config.h"
#include "abspath.h"
#include "dir.h"
#include "json-writer.h"
#include "lockfile.h"
#include "path.h"
#include "repository.h"
#include "read-cache-ll.h"
#include "setup.h"
#include "strbuf.h"
#include "xfile/protect.h"

static const char xfile_usage[] =
	"usage: git xfile add [--dry-run] [--to=<device>...] [--serve-via=<device>...] [--local-only] [--ttl=<duration>] -- <path>\n"
	"   or: git xfile del -- <path>\n"
	"   or: git xfile clean\n"
	"   or: git xfile list [--available] [--json]\n"
	"   or: git xfile clone [--host=<name-or-address>] [--dir=<name> | --file=<path>] [--sealed-only]";

static const char service_usage[] =
	"usage: git xfile--service identity init\n"
	"   or: git xfile--service identity show\n"
	"   or: git xfile--service keychain import\n"
	"   or: git xfile--service audit [--json]\n"
	"   or: git xfile--service config check --file <profile>\n"
	"   or: git xfile--service config import --file <profile>\n"
	"   or: git xfile--service run --role=peer\n"
	"   or: git xfile--service run --role=relay --listen=<endpoint>\n"
	"   or: git xfile--service gc\n"
	"   or: git xfile--service protect release -- <path>";

#ifndef _WIN32
# include "xfile/xfpeer.h"
# include "xfile/xfrelay.h"
# include "xfile/xfcrypto.h"
# include <sys/file.h>

static const char *const reasons[] = {
	"ok", "operation failed", "invalid argument, use git xfile -h",
	"working tree, tracked path, or local data conflicts with this operation",
	"identity, unlock file, or paired workspace profile is unavailable",
	"no accessible authorized source", "authentication, protocol, or integrity failure",
	"storage or I/O failure", "select one source or item explicitly"
};

struct listing {
	int json;
	struct json_writer jw;
};

static int print_item(const struct xv_item *item, void *data)
{
	struct listing *list = data;
	const char *state = item->expires && (uint64_t)time(NULL) >= item->expires ?
				    "expired" :
			    item->received ? (item->materialized ? "ready" : "sealed") :
					     "published";
	if (list->json) {
		jw_array_inline_begin_object(&list->jw);
		jw_object_string(&list->jw, "path", item->path);
		jw_object_string(&list->jw, "kind", item->kind == 'd' ? "dir" : "file");
		jw_object_string(&list->jw, "state", state);
		jw_object_intmax(&list->jw, "bytes", item->bytes);
		jw_object_intmax(&list->jw, "expires", item->expires);
		jw_end(&list->jw);
	} else
		printf("%s\t%s\t%s\n", state, item->kind == 'd' ? "dir" : "file", item->path);
	return 0;
}

static int same_or_below(const char *path, const char *root)
{
	size_t n = strlen(root);
	return !strncmp(path, root, n) && (path[n] == '/' || !path[n] || (n == 1 && root[0] == '/'));
}

static int owned_dir(const char *path, int create)
{
	struct stat st;
	if (lstat(path, &st) && errno == ENOENT && create) {
		if (mkdir(path, 0700) && errno != EEXIST)
			return 7;
	}
	if (lstat(path, &st))
		return errno == ENOENT ? 5 : 7;
	return S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077) ? 0 : 4;
}

/* A worktree can be removed and another repository cloned at the same path.
 * Keep its random local instance outside every Git object and ref. Use a
 * separate domain-bound digest for the workspace profile and exact origin. */
static int local_record(struct repository *r, const char *name, int create,
			const unsigned char *expected, unsigned char value[32])
{
	char *file = repo_git_path(r, "%s", name);
	struct lock_file lock = LOCK_INIT;
	unsigned char in[33];
	ssize_t n;
	struct stat st;
	int fd = -1, wr = -1, rc = 4;
	if (create) {
		wr = hold_lock_file_for_update_timeout(&lock, file, LOCK_NO_DEREF, 2000);
		if (wr < 0) {
			rc = 7;
			goto out;
		}
	}
	fd = open(file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
		    st.st_nlink != 1 || st.st_size != 32)
			goto out;
		n = read_in_full(fd, in, sizeof(in));
		if (n != 32 || (expected && memcmp(in, expected, 32)))
			goto out;
		memcpy(value, in, 32);
		rc = 0;
	} else if (errno == ENOENT) {
		if (!create) {
			rc = 5;
			goto out;
		}
		if (expected)
			memcpy(value, expected, 32);
		else if (xf_random(value, 32)) {
			rc = 7;
			goto out;
		}
		rc = 7;
		if (fchmod(wr, 0600) || write_in_full(wr, value, 32) < 0 || fsync(wr) ||
		    commit_lock_file(&lock))
			goto out;
		rc = 0;
	}
out:
	if (fd >= 0)
		close(fd);
	rollback_lock_file(&lock);
	free(file);
	return rc;
}

/* For a local-only publication no profile is necessary. Once a grant or
 * network operation binds this instance, refreshing it requires the same
 * trusted workspace ID and remote. Reusing a former checkout gets a fresh
 * instance even when it has the exact same pathname. */
static int binding(struct repository *r, const struct xv_ctx *ctx, int network)
{
	unsigned char workspace[16], digest[32], stored[32];
	struct xf_sha256_ctx hash;
	char *origin = NULL;
	int rc;
	if (!network) {
		rc = local_record(r, "xfile-binding", 0, NULL, stored);
		if (rc == 5)
			return 0;
		if (rc)
			return rc;
	}
	if (xp_workspace(ctx->root, workspace))
		return 4;
	rc = repo_config_get_string(r, "remote.origin.url", &origin);
	if (rc < 0)
		return 4;
	xf_sha256_init(&hash);
	xf_sha256_update(&hash, "git-xfile:workspace-origin", 26);
	xf_sha256_update(&hash, workspace, sizeof(workspace));
	if (origin)
		xf_sha256_update(&hash, origin, strlen(origin));
	xf_sha256_final(&hash, digest);
	free(origin);
	return local_record(r, "xfile-binding", network, digest, stored);
}

/* Check all effective locations before creating even the first credential.
 * An external vault never makes it safe to put the identity in a checkout. */
static int overlaps_dir(const char *a, const char *b)
{
	return same_or_below(a, b) || same_or_below(b, a);
}

static int device_paths(struct repository *r, struct strbuf *store)
{
	char home[XV_PATH], key[XV_PATH];
	const char *custom = getenv("XFILE_VAULT_DIR");
	struct strbuf state = STRBUF_INIT, vault = STRBUF_INIT, unlock = STRBUF_INIT;
	struct strbuf boundary = STRBUF_INIT;
	const char *paths[3];
	size_t i;
	int rc = 4;

	if (xp_state_path(home) || xp_file_path(key))
		goto done;
	strbuf_addstr(store, custom && *custom ? custom : home);
	if (!is_absolute_path(store->buf) ||
	    !strbuf_realpath_forgiving(&vault, store->buf, 0) ||
	    !strbuf_realpath_forgiving(&state, home, 0))
		goto done;
	if (*key && (!strbuf_realpath_forgiving(&unlock, key, 0) ||
		     overlaps_dir(unlock.buf, state.buf) ||
		     overlaps_dir(unlock.buf, vault.buf)))
		goto done;
	if (r) {
		paths[0] = repo_get_git_dir(r);
		paths[1] = repo_get_common_dir(r);
		paths[2] = repo_get_work_tree(r);
		for (i = 0; i < ARRAY_SIZE(paths); i++) {
			if (!paths[i])
				continue;
			if (!strbuf_realpath(&boundary, paths[i], 0) ||
			    overlaps_dir(state.buf, boundary.buf) ||
			    overlaps_dir(vault.buf, boundary.buf) ||
			    (*key && overlaps_dir(unlock.buf, boundary.buf)))
				goto done;
		}
	}
	rc = 0;
done:
	strbuf_release(&boundary);
	strbuf_release(&state);
	strbuf_release(&vault);
	strbuf_release(&unlock);
	return rc;
}

static int prepare_device(struct repository *r, int legacy_local)
{
	unsigned char instance[32];
	int rc = r ? local_record(r, "xfile-instance", 0, NULL, instance) : 5;

	if (rc && rc != 5)
		return rc;
	/* A used checkout can outlive a separately mounted identity directory. */
	if (!rc) {
		rc = xp_bootstrap(0);
		if (rc == 4 && legacy_local)
			rc = xp_legacy_local();
		return rc;
	}
	return xp_bootstrap(1);
}

/* Address a worktree by its local absolute path; bind the network identity
 * separately using the locally imported project profile. */
static int context(struct repository *r, struct xv_ctx *ctx, struct strbuf *store,
		   struct strbuf *root, int create, int legacy_local)
{
	unsigned char digest[32], instance[32];
	struct xf_sha256_ctx hash;
	int rc;
	size_t i;

	if (!r || !r->gitdir || !repo_get_work_tree(r) ||
	    !strbuf_realpath(root, repo_get_work_tree(r), 0))
		return 2;
	rc = device_paths(r, store);
	if (!rc)
		rc = prepare_device(r, legacy_local);
	if (rc)
		return rc;
	if (create && safe_create_leading_directories_no_share(store->buf) < 0)
		return 7;
	rc = owned_dir(store->buf, create);
	if (rc)
		return rc;
	strbuf_addstr(store, "/trees");
	rc = owned_dir(store->buf, create);
	if (rc)
		return rc;
	rc = local_record(r, "xfile-instance", create, NULL, instance);
	if (rc)
		return rc;
	xf_sha256_init(&hash);
	xf_sha256_update(&hash, instance, sizeof(instance));
	xf_sha256_update(&hash, root->buf, root->len);
	xf_sha256_final(&hash, digest);
	strbuf_addch(store, '/');
	for (i = 0; i < sizeof(digest); i++)
		strbuf_addf(store, "%02x", digest[i]);
	rc = owned_dir(store->buf, create);
	if (rc)
		return rc;
	ctx->store = store->buf;
	ctx->root = root->buf;
	return xp_wrap(ctx->wrap);
}

static char *item_path(const char *prefix, const char *s, int stored)
{
	struct strbuf b = STRBUF_INIT;
	while (starts_with(s, "./"))
		s += 2;
	if (!*s || is_absolute_path(s))
		return NULL;
	if (prefix)
		strbuf_addstr(&b, prefix);
	strbuf_addstr(&b, s);
	while (b.len && b.buf[b.len - 1] == '/')
		strbuf_setlen(&b, b.len - 1);
	if (stored ? xv_stored_path_ok(b.buf) : xv_path_ok(b.buf))
		return strbuf_detach(&b, NULL);
	strbuf_release(&b);
	return NULL;
}

static int install_guard(const char *path, char kind, void *arg)
{
	return xv_path_ok(path) ? xfile_install_rule(arg, path, kind) : 2;
}

struct apply_index {
	struct repository *repo;
	struct lock_file lock;
};
static void release_apply_index(void *data)
{
	struct apply_index *apply = data;
	rollback_lock_file(&apply->lock);
}
static int lock_apply_index(const char *path, char kind, void *data)
{
	struct apply_index *apply = data;
	int rc;
	if (repo_hold_locked_index(apply->repo, &apply->lock, 0) < 0)
		return 3;
	if (apply->repo->index)
		discard_index(apply->repo->index);
	rc = install_guard(path, kind, apply->repo);
	if (rc)
		release_apply_index(apply);
	return rc;
}

static int parse_expiry(const char *text, uint64_t *value)
{
	char *end;
	uintmax_t n, mul, now = time(NULL);
	if (!*text || *text < '1' || *text > '9')
		return 2;
	errno = 0;
	n = strtoumax(text, &end, 10);
	if (errno || end == text || !*end || end[1] || (*end != 'h' && *end != 'd'))
		return 2;
	mul = *end == 'd' ? 86400 : 3600;
	if (n > (INT64_MAX - now) / mul)
		return 2;
	*value = now + n * mul;
	return 0;
}

struct options {
	const char *path, *host, *dir, *file, *to[XV_ACL], *via[XV_ACL];
	size_t recipients, delegates;
	uint64_t expires;
	int dry, local, ttl, available, json, sealed;
};

static int parse_args(int argc, const char **argv, struct options *o)
{
	const char *op = argv[1];
	int add = !strcmp(op, "add"), del = !strcmp(op, "del"), list = !strcmp(op, "list");
	int clone = !strcmp(op, "clone"), i, end = 0;
	if (!add && !del && !list && !clone && strcmp(op, "clean"))
		return 2;
	for (i = 2; i < argc; i++) {
		const char *a = argv[i], *v;
		if (!end && !strcmp(a, "--")) {
			end = 1;
			continue;
		}
		if (!end && *a == '-') {
			if (add && !strcmp(a, "--dry-run"))
				o->dry = 1;
			else if (add && !strcmp(a, "--local-only"))
				o->local = 1;
			else if (add && skip_prefix(a, "--to=", &v) && *v && o->recipients < XV_ACL)
				o->to[o->recipients++] = v;
			else if (add && skip_prefix(a, "--serve-via=", &v) && *v && o->delegates < XV_ACL)
				o->via[o->delegates++] = v;
			else if (add && !o->ttl && skip_prefix(a, "--ttl=", &v) && !parse_expiry(v, &o->expires))
				o->ttl = 1;
			else if (list && !strcmp(a, "--available"))
				o->available = 1;
			else if (list && !strcmp(a, "--json"))
				o->json = 1;
			else if (clone && !strcmp(a, "--sealed-only"))
				o->sealed = 1;
			else if (clone && !o->host && skip_prefix(a, "--host=", &v) && *v)
				o->host = v;
			else if (clone && !o->dir && skip_prefix(a, "--dir=", &v) && *v)
				o->dir = v;
			else if (clone && !o->file && skip_prefix(a, "--file=", &v) && *v)
				o->file = v;
			else
				return 2;
		} else if ((add || del) && !o->path)
			o->path = a;
		else
			return 2;
	}
	return ((add || del) && !o->path) || (o->local && o->recipients) ||
			       (o->dir && o->file) ?
		       2 :
		       0;
}

/* Serialize publish and explicit release across processes without holding
 * the general Git index lock during hashing/encryption. A kernel lock has
 * no stale owner after a crash. Receive commits under the vault and index
 * locks; it never needs this publication mutex. */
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

static int execute(struct repository *r, const struct xv_ctx *ctx, const char *op,
		   const struct options *o, const char *path)
{
	struct lock_file lock = LOCK_INIT;
	unsigned char acl[XV_ACL][32], via[XV_ACL][32];
	size_t i;
	int pubfd, rc = 0;
	if (o->available)
		return xp_fetch(ctx, NULL, NULL, NULL, 1, o->json, 0, NULL, NULL);
	if (!strcmp(op, "list")) {
		struct listing l = { .json = o->json, .jw = JSON_WRITER_INIT };
		if (l.json)
			jw_array_begin(&l.jw, 0);
		rc = xv_list(ctx, NULL, print_item, &l);
		if (l.json && !rc) {
			jw_end(&l.jw);
			puts(l.jw.json.buf);
		}
		jw_release(&l.jw);
		return rc;
	}
	if (!strcmp(op, "clean") || !strcmp(op, "del")) {
		struct xv_summary summary = { 0 };
		rc = path ? xv_del_report(ctx, path, &summary) : xv_clean_report(ctx, &summary);
		if (!rc && !path)
			rc = xp_gc_parts(ctx, 1);
		if (!rc)
			printf("withdrew %" PRIu64 " publication(s), removed %" PRIu64
			       " subscription(s); %" PRIu64 " logical bytes; retained working files and ignore rules\n",
			       summary.publications, summary.subscriptions, summary.bytes);
		return rc;
	}
	if (!strcmp(op, "clone")) {
		struct xv_ctx download = *ctx;
		struct xv_transfer transfer = { .release_guard = release_apply_index };
		struct apply_index apply = { .repo = r, .lock = LOCK_INIT };
		if (!o->sealed && (o->file || (o->dir && strchr(o->dir,'/')))) {
			const char *target = o->file ? o->file : o->dir;
			if (!xv_path_ok(target)) return 2;
			rc = xv_can_apply(ctx,target);
			if (rc) return rc;
		}
		rc = xv_begin_transfer(&download, &transfer);
		if (!rc)
			rc = xp_fetch(&download, o->host, o->dir, o->file, 0, 0, o->sealed, lock_apply_index, &apply);
		return rc;
	}
	pubfd = publication_lock(r);
	if (pubfd < 0)
		return 3;
	if (repo_hold_locked_index(r, &lock, 0) < 0) {
		close(pubfd);
		return 3;
	}
	{
		struct stat st;
		if (lstat(path, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) {
			rc = 2;
			goto out;
		}
		if (xfile_tracked(r, path)) {
			rc = 3;
			goto out;
		}
		if ((o->recipients || o->delegates) && (rc = xp_check_root(ctx->root)))
			goto out;
		for (i = 0; i < o->recipients; i++) {
			size_t j;
			if ((rc = xp_peer_key(o->to[i], acl[i])))
				goto out;
			for (j = 0; j < i; j++)
				if (!memcmp(acl[i], acl[j], 32)) {
					rc = 2;
					goto out;
				}
		}
		for (i = 0; i < o->delegates; i++) {
			size_t j;
			if ((rc = xp_peer_key(o->via[i], via[i])))
				goto out;
			for (j = 0; j < i; j++)
				if (!memcmp(via[i], via[j], 32)) {
					rc = 2;
					goto out;
				}
		}
		if (!o->dry && (rc = install_guard(path, S_ISDIR(st.st_mode) ? 'd' : 'f', r)))
			goto out;
		rollback_lock_file(&lock);
		rc = xv_add_via(ctx, path, (const unsigned char(*)[32])acl, o->recipients, o->recipients > 0 || o->local,
				o->expires, o->ttl, o->dry, (const unsigned char(*)[32])via, o->delegates,
				o->delegates > 0 || o->local);
		if (!rc && o->dry) {
			struct xv_summary summary = { 0 };
			rc = xv_preview(ctx, path, &summary);
			if (!rc)
				printf("preview: %" PRIu64 " entries, %" PRIu64 " bytes\n", summary.entries, summary.bytes);
		}
	}
out:
	rollback_lock_file(&lock);
	close(pubfd);
	return rc;
}

static int path_in_use(const struct xv_item *item, void *arg)
{
	return !strcmp(item->path, arg) ? 3 : 0;
}

static int release_rule(struct repository *r, const struct xv_ctx *ctx, const char *path)
{
	struct lock_file lock = LOCK_INIT;
	int pubfd = publication_lock(r);
	int rc = 3;
	if (pubfd < 0)
		return 3;
	if (repo_hold_locked_index(r, &lock, 0) >= 0) {
		rc = xv_list(ctx, NULL, path_in_use, (void *)path);
		if (!rc)
			rc = xfile_release_rule(r, path);
		rollback_lock_file(&lock);
	}
	close(pubfd);
	return rc;
}

static void audit_keys(struct json_writer *jw, const char *name,
		       const unsigned char keys[][32], unsigned count)
{
	unsigned i;
	jw_object_inline_begin_array(jw, name);
	for (i = 0; i < count; i++) {
		char hex[65];
		xp_hex(keys[i], 32, hex);
		jw_array_string(jw, hex);
	}
	jw_end(jw);
}

static int print_event(const struct xv_event *event, void *data)
{
	struct listing *list = data;
	char hex[33];
	if (!list->json) {
		printf("%" PRIu64 "\t%" PRIu64 "\t%s\t%s\n", event->sequence,
		       event->timestamp, event->operation, event->path);
		return 0;
	}
	jw_array_inline_begin_object(&list->jw);
	jw_object_intmax(&list->jw, "sequence", event->sequence);
	jw_object_intmax(&list->jw, "timestamp", event->timestamp);
	jw_object_string(&list->jw, "operation", event->operation);
	jw_object_string(&list->jw, "path", event->path);
	xp_hex(event->share, sizeof(event->share), hex);
	jw_object_string(&list->jw, "share", hex);
	xp_hex(event->version, sizeof(event->version), hex);
	jw_object_string(&list->jw, "version", hex);
	jw_object_intmax(&list->jw, "epoch", event->epoch);
	jw_object_intmax(&list->jw, "changes", event->changes);
	audit_keys(&list->jw, "recipients", event->acl, event->recipients);
	audit_keys(&list->jw, "delegates", event->via, event->delegates);
	jw_end(&list->jw);
	return 0;
}

static int audit_log(const struct xv_ctx *ctx, int json)
{
	struct listing list = { .json = json, .jw = JSON_WRITER_INIT };
	int rc;
	if (json)
		jw_array_begin(&list.jw, 0);
	rc = xv_audit(ctx, print_event, &list);
	if (json && !rc) {
		jw_end(&list.jw);
		puts(list.jw.json.buf);
	}
	jw_release(&list.jw);
	return rc;
}

static int report_result(int rc)
{
	if (rc)
		fprintf(stderr, "xfile: %s (exit %d)\n",
			rc >= 1 && rc <= 8 ? reasons[rc] : "operation interrupted", rc);
	return rc < 0 ? 7 : rc;
}
#endif

int cmd_xfile(int argc, const char **argv, const char *prefix, struct repository *repo)
{
#ifndef _WIN32
	struct options o = { 0 };
	struct xv_ctx ctx = { 0 };
	struct strbuf store = STRBUF_INIT, root = STRBUF_INIT;
	char *path = NULL;
	int rc;
#endif
	if (argc == 2 && !strcmp(argv[1], "--version")) {
		puts("git xfile 1.4-dev.3");
		return 0;
	}
	if (argc <= 1 || (argc == 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help-all")))) {
		puts(xfile_usage);
		return argc <= 1 ? 2 : 0;
	}
#ifdef _WIN32
	return error("XFile data services require a supported POSIX build");
#else
	rc = parse_args(argc, argv, &o);
	if (rc)
		return report_result(rc);
	if (o.path && !(path = item_path(prefix, o.path, !strcmp(argv[1], "del"))))
		return report_result(2);
	rc = context(repo, &ctx, &store, &root, strcmp(argv[1], "list") || o.available,
		     !o.available && !o.recipients && !o.delegates && strcmp(argv[1], "clone"));
	if (!rc && (o.available || !strcmp(argv[1], "clone") || !strcmp(argv[1], "add")))
		rc = binding(repo, &ctx, o.available || o.recipients || o.delegates || !strcmp(argv[1], "clone"));
	if (rc == 5 && !strcmp(argv[1], "list") && !o.available) {
		if (o.json)
			puts("[]");
		rc = 0;
	} else if (!rc)
		rc = execute(repo, &ctx, argv[1], &o, path);
	free(path);
	xf_wipe(ctx.wrap, sizeof(ctx.wrap));
	strbuf_release(&store);
	strbuf_release(&root);
	return report_result(rc);
#endif
}

int cmd_xfile_service(int argc, const char **argv, const char *prefix, struct repository *repo)
{
#ifndef _WIN32
	struct xv_ctx ctx = { 0 };
	struct strbuf store = STRBUF_INIT, root = STRBUF_INIT;
	int rc;
#endif
	if (argc < 2 || (argc == 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help-all")))) {
		puts(service_usage);
		return argc < 2 ? 2 : 0;
	}
#ifdef _WIN32
	return error("XFile data services require a supported POSIX build");
#else
	if (argc == 4 && !strcmp(argv[1], "run") && !strcmp(argv[2], "--role=relay") &&
	    starts_with(argv[3], "--listen="))
		return report_result(xp_relay_run(argv[3] + 9));
	if (strcmp(argv[1], "run") && strcmp(argv[1], "gc") &&
	    strcmp(argv[1], "protect") && strcmp(argv[1], "audit")) {
		const char *show[] = { "identity", "show" };
		int ident = argc == 3 && !strcmp(argv[1], "identity") &&
			(!strcmp(argv[2], "init") || !strcmp(argv[2], "show"));
		int config = argc == 5 && !strcmp(argv[1], "config") &&
			(!strcmp(argv[2], "check") || !strcmp(argv[2], "import")) &&
			!strcmp(argv[3], "--file");
		int import_key = argc == 3 && !strcmp(argv[1], "keychain") &&
			!strcmp(argv[2], "import");

		if (!ident && !config && !import_key)
			return report_result(2);
		rc = device_paths(repo, &store);
		if (!rc && !import_key)
			rc = prepare_device(repo, 0);
		if (!rc)
			rc = ident ? xp_service(NULL, ARRAY_SIZE(show), show) :
				xp_service(NULL, argc - 1, argv + 1);
		goto done;
	}
	if (!strcmp(argv[1], "audit")) {
		unsigned char instance[32];

		if (!(argc == 2 || (argc == 3 && !strcmp(argv[2], "--json"))) ||
		    !repo || !repo_get_work_tree(repo))
			return report_result(2);
		/* There can be no audit events before the first registration. */
		rc = local_record(repo, "xfile-instance", 0, NULL, instance);
		if (!rc)
			rc = context(repo, &ctx, &store, &root, 0, 1);
	} else {
		rc = context(repo, &ctx, &store, &root, 1, strcmp(argv[1], "run"));
	}
	if (rc == 5 && !strcmp(argv[1], "audit")) {
		if (argc == 3)
			puts("[]");
		rc = 0;
		goto done;
	}
	if (!rc && !strcmp(argv[1], "run"))
		rc = binding(repo, &ctx, 1);
	if (!rc && !strcmp(argv[1], "audit"))
		rc = audit_log(&ctx, argc == 3);
	else if (!rc && !strcmp(argv[1], "gc")) {
		rc = argc == 2 ? xv_gc(&ctx) : 2;
		if (!rc)
			rc = xp_gc_parts(&ctx, 0);
	} else if (!rc && !strcmp(argv[1], "protect")) {
		char *path = NULL;
		rc = 2;
		if (argc == 5 && !strcmp(argv[2], "release") && !strcmp(argv[3], "--") &&
		    (path = item_path(prefix, argv[4], 1)))
			rc = release_rule(repo, &ctx, path);
		free(path);
	} else if (!rc)
		rc = xp_service(&ctx, argc - 1, argv + 1);
done:
	xf_wipe(ctx.wrap, sizeof(ctx.wrap));
	strbuf_release(&store);
	strbuf_release(&root);
	return report_result(rc);
#endif
}
