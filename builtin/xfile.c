#include "builtin.h"
#include "config.h"
#include "abspath.h"
#include "dir.h"
#include "json-writer.h"
#include "lockfile.h"
#include "path.h"
#include "parse.h"
#include "quote.h"
#include "repository.h"
#include "read-cache-ll.h"
#include "setup.h"
#include "strbuf.h"
#include "xfile/protect.h"

static const char xfile_quick_help[] =
	"Share working files directly between devices in the same Git project.\n"
	"\n"
	"  On the publisher:\n"
	"    git xfile add xfdoc          Register a directory on this device.\n"
	"    git xfile link               Publish eligible directories to project writers.\n"
	"  On the receiver:\n"
	"    git xfile clone              Choose a publisher and what to download.\n"
	"\n"
	"  Send just one file to one device:\n"
	"    git xfile id                              Receiver: show the public device ID.\n"
	"    git xfile add --local-only -- model.step  Publisher: register the file privately.\n"
	"    git xfile link --file=model.step --to=<device-id>\n"
	"    git xfile clone                           Receiver: choose the offered file.\n"
	"\n"
	"Keep the publisher online. Use git xfile link --stop before changing a running share.\n"
	"Use git xfile list to see local entries, or git xfile --help-all for all options.";

static const char xfile_usage[] =
	"usage: git xfile add [--dry-run] [--to=<device>...] [--serve-via=<device>...] [--local-only] [--ttl=<duration>] -- <path>\n"
	"   or: git xfile id\n"
	"   or: git xfile del -- <path>\n"
	"   or: git xfile clean\n"
	"   or: git xfile link [--dir=<path> | --all | --auto] [--name=<alias>] [--foreground] | --stop\n"
	"   or: git xfile link --file=<path> --to=<device-id-or-paired-alias> [--name=<alias>] [--foreground]\n"
	"   or: git xfile clone [--host=<name-or-address>] [--dir=<path> | --all] [--sealed-only]\n"
	"   or: git xfile list [--available] [--json]\n"
	"   or: git xfile invite (--dir=<path> | --all) [--name=<alias>] [--interface=<IPv4-or-none>] [--port=<port>] [--data-port=<port>] [--code]\n"
	"   or: git xfile clone [--interactive] [--connect=tcp:<IPv4>:<port>] [--name=<alias>] [--interface=<IPv4-or-none>] [--code]\n"
	"   or: git xfile clone [--host=<name-or-address>] [--dir=<name> | --file=<path>] [--sealed-only]";

static const char xfile_link_help[] =
	"link --auto uses automatically shareable directories after a saved selection.\n"
	"link --all explicitly grants access to all current local directory snapshots, including private ones.";

static const char service_usage[] =
	"usage: git xfile--service identity init\n"
	"   or: git xfile--service hub init --origin=<url> --endpoint=tcp:<host>:<port> --bundle=<file>\n"
	"   or: git xfile--service hub enroll --bundle=<file>\n"
	"   or: git xfile--service hub run --listen=tcp:<address>:<port>\n"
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
# include "xfile/xfinvite.h"
# include "xfile/xfpair-store.h"
# include "xfile/xfrelay.h"
# include "xfile/xflink-config.h"
# include "xfile/xfbulletin.h"
# include "xfile/xflink-service.h"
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
	if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
		error("XFile vault directory must be private and owned by the current user: %s", path);
		return 4;
	}
	return 0;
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
static int binding_digest(struct repository *r, const unsigned char workspace[16],
			  unsigned char digest[32])
{
	struct xf_sha256_ctx hash;
	char *origin = NULL;
	if (repo_config_get_string(r, "remote.origin.url", &origin) < 0)
		return 4;
	xf_sha256_init(&hash);
	xf_sha256_update(&hash, "git-xfile:workspace-origin", 26);
	xf_sha256_update(&hash, workspace, 16);
	if (origin)
		xf_sha256_update(&hash, origin, strlen(origin));
	xf_sha256_final(&hash, digest);
	free(origin);
	return 0;
}

static int binding(struct repository *r, const struct xv_ctx *ctx, int network)
{
	unsigned char workspace[16], digest[32], stored[32];
	int rc;
	if (!network) {
		rc = local_record(r, "xfile-binding", 0, NULL, stored);
		if (rc == 5)
			return 0;
		if (rc)
			return rc;
	}
	if (xp_workspace(ctx->root, workspace) || binding_digest(r, workspace, digest))
		return 4;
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

	if (xp_pin_state_path(home) || xp_file_path(key))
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
	if (rc) {
		if (rc == 4)
			error("XFile device or vault paths are invalid, overlap the checkout, or conflict with the unlock backend");
		return rc;
	}
	rc = prepare_device(r, legacy_local);
	if (rc) {
		if (rc == 4)
			error("cannot initialize or unlock this account's XFile device in this checkout; check its original state directory and unlock backend");
		return rc;
	}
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
	rc = xp_wrap(ctx->wrap);
	if (rc == 4)
		error("cannot load the unlock material for this checkout's XFile vault");
	return rc;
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
	const char *iface, *connect, *name;
	int interactive, after_clone, all, code, foreground, stop;
	int auto_scope;
	unsigned port, data_port;
};

/* Keep the port syntax identical for bind and connect. */
static int port_number(const char *value, unsigned *port)
{
	unsigned long parsed;
	if (!*value || strlen(value) > 5 || strspn(value, "0123456789") != strlen(value))
		return 0;
	parsed = strtoul(value, NULL, 10);
	if (!parsed || parsed > 65535)
		return 0;
	*port = (unsigned)parsed;
	return 1;
}

static int parse_args(int argc, const char **argv, struct options *o)
{
	const char *op = argv[1];
	int add = !strcmp(op, "add"), del = !strcmp(op, "del"), list = !strcmp(op, "list");
	int clone = !strcmp(op, "clone"), invite = !strcmp(op, "invite"), i, end = 0;
	int link = !strcmp(op, "link");
	if (!add && !del && !list && !clone && !invite && !link && strcmp(op, "clean"))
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
			else if ((add || link) && skip_prefix(a, "--to=", &v) && *v && o->recipients < XV_ACL)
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
			else if (clone && !strcmp(a, "--interactive"))
				o->interactive = 1;
			else if (clone && !strcmp(a, "--after-clone"))
				o->after_clone = 1;
			else if (clone && !o->connect && skip_prefix(a, "--connect=", &v) && *v)
				o->connect = v;
			else if ((invite || clone) && !strcmp(a, "--code"))
				o->code = 1;
			else if ((invite || clone || link) && !o->name && skip_prefix(a, "--name=", &v) && *v)
				o->name = v;
			else if ((invite || clone) && !o->iface && skip_prefix(a, "--interface=", &v) && *v)
				o->iface = v;
			else if (link && !strcmp(a, "--foreground"))
				o->foreground = 1;
			else if (link && !strcmp(a, "--auto"))
				o->auto_scope = 1;
			else if (link && !strcmp(a, "--stop"))
				o->stop = 1;
			else if ((invite || link || clone) && !strcmp(a, "--all"))
				o->all = 1;
			else if (invite && !o->port && skip_prefix(a, "--port=", &v)) {
				if (!port_number(v, &o->port))
					return 2;
			} else if (invite && !o->data_port && skip_prefix(a, "--data-port=", &v)) {
				if (!port_number(v, &o->data_port))
					return 2;
			} else if ((invite || clone || link) && !o->dir && skip_prefix(a, "--dir=", &v) && *v)
				o->dir = v;
			else if ((clone || link) && !o->file && skip_prefix(a, "--file=", &v) && *v)
				o->file = v;
			else
				return 2;
		} else if ((add || del) && !o->path)
			o->path = a;
		else
			return 2;
	}
	if (link && o->auto_scope && (o->dir || o->file || o->all || o->stop || o->recipients))
		return 2;
	if ((link && o->stop && argc != 3) || ((link || clone) && o->all && (o->dir || o->file || o->connect || o->code || o->iface || o->interactive)))
		return 2;
	if (link && (o->recipients > 1 || !!o->file != !!o->recipients))
		return 2;
	if (invite && (!!o->all == !!o->dir))
		return 2;
	if (clone && ((o->after_clone && !o->interactive) ||
	    ((o->interactive || o->connect || o->name || o->iface || o->code) && (o->dir || o->file)) ||
	    (o->connect && o->host)))
		return 2;
	return ((add || del) && !o->path) || (o->local && o->recipients) ||
			       (o->dir && o->file) ?
		       2 :
		       0;
}

#define DATA_PORT 47362
#define DEFAULT_LISTEN "tcp:0.0.0.0:47362"

struct pairing {
	struct repository *repo;
	const struct xv_ctx *ctx;
	struct xp_profile base;
	struct xv_item *offers;
	size_t count, alloc;
	const char *wanted;
	char source[XP_ALIAS], advertised[XP_ALIAS];
	unsigned char origin[32];
};

static int can_prompt(void)
{
	return isatty(STDIN_FILENO) && isatty(STDERR_FILENO) &&
		git_env_bool("GIT_TERMINAL_PROMPT", 1);
}

static const char *invite_interface(const struct options *o)
{
	return o->iface ? o->iface : getenv("XFILE_INVITE_INTERFACE");
}

static int project_origin(struct repository *r, unsigned char digest[32])
{
	char *url = NULL;
	if (!r || repo_config_get_string(r, "remote.origin.url", &url) || !url || !*url) {
		free(url);
		return 4;
	}
	xf_sha256(url, strlen(url), digest);
	free(url);
	return 0;
}

static int collect_directory(const struct xv_item *item, void *data)
{
	struct pairing *pair = data;
	if (item->kind != 'd' || item->received ||
	    (item->expires && item->expires <= (uint64_t)time(NULL)) ||
	    (pair->wanted && strcmp(pair->wanted, item->path)))
		return 0;
	if (pair->count >= XV_PAIR_MAX) {
		error("too many directories for one invitation; use --dir");
		return 2;
	}
	ALLOC_GROW(pair->offers, pair->count + 1, pair->alloc);
	pair->offers[pair->count++] = *item;
	return 0;
}

/* Check the binding before a new profile can become visible. A damaged or
 * removed profile cannot replace a workspace already bound to this checkout. */
static int check_pair(const unsigned char workspace[16], const struct xp_node *remote,
		       void *opaque)
{
	struct pairing *pair = opaque;
	unsigned char stored[32], expected[32], origin[32];
	int rc;
	repo_config_clear(pair->repo);
	if (project_origin(pair->repo, origin) || memcmp(origin, pair->origin, sizeof(origin)) ||
	    (*pair->advertised && strcmp(pair->advertised, remote->alias)))
		return 4;
	rc = local_record(pair->repo, "xfile-binding", 0, NULL, stored);
	if (rc != 5 && (rc || !pair->base.pair_existing ||
			binding_digest(pair->repo, workspace, expected) ||
			memcmp(stored, expected, sizeof(stored))))
		return 4;
	if ((pair->count || pair->base.pair_existing) && memcmp(workspace, pair->base.workspace, 16))
		return 4;
	if (!pair->count)
		memcpy(pair->base.workspace, workspace, 16);
	return xp_pair_check(&pair->base, remote->alias, remote->pub, remote->endpoint);
}

static int accept_pair(const unsigned char workspace[16], const struct xp_node *remote,
		       void *opaque)
{
	struct pairing *pair = opaque;
	int rc = check_pair(workspace, remote, opaque);
	if (rc)
		return rc;
	rc = xp_pair_merge(&pair->base, remote->alias, remote->pub, remote->endpoint);
	if (!rc)
		rc = binding(pair->repo, pair->ctx, 1);
	if (!rc && pair->count)
		rc = xv_pair_grant(pair->ctx, pair->offers, pair->count, remote->pub);
	if (!rc)
		xsnprintf(pair->source, sizeof(pair->source), "%s", remote->alias);
	return rc;
}

static int invite(struct repository *r, const struct xv_ctx *ctx, const struct options *o,
		  const char *dir)
{
	struct pairing pair = { .repo = r, .ctx = ctx, .wanted = dir };
	char listen[XP_ENDPOINT], host[XP_ENDPOINT], port[6];
	int fd = -1, rc;
	unsigned data_port;
	size_t i;
	rc = project_origin(r, pair.origin);
	if (rc) {
		error("set remote.origin.url to the same project URL on both devices");
		return rc;
	}
	rc = xv_list(ctx, NULL, collect_directory, &pair);
	if (rc)
		goto out;
	if (!pair.count) {
		error("no matching, unexpired, locally published directory; use git xfile add first");
		rc = 5;
		goto out;
	}
	xsnprintf(listen, sizeof(listen), "tcp:0.0.0.0:%u", o->data_port ? o->data_port : DATA_PORT);
	rc = xp_pair_prepare(ctx->root, o->name, listen, NULL, &pair.base);
	if (rc)
		goto out;
	if (xp_endpoint(pair.base.listen, host, sizeof(host), port) != 0) {
		error("interactive invitations require a TCP data listener");
		rc = 2;
		goto out;
	}
	data_port = (unsigned)strtoul(port, NULL, 10);
	if ((o->data_port && o->data_port != data_port) ||
	    (o->name && strcmp(o->name, pair.base.name))) {
		error("requested name or data port conflicts with this project's existing profile");
		rc = 3;
		goto out;
	}
	if (data_port == (o->port ? o->port : XI_DEFAULT_INVITE_PORT)) {
		error("use distinct invitation and data ports");
		rc = 2;
		goto out;
	}
	fd = xp_socket_open(pair.base.listen, 1);
	if (fd < 0) {
		error("cannot bind data listener %s; stop the existing listener or choose an available port", pair.base.listen);
		rc = 5;
		goto out;
	}
	fprintf(stderr, "Invitation grants the accepted device access to %zu published director%s:\n",
		pair.count, pair.count == 1 ? "y" : "ies");
	for (i = 0; i < pair.count; i++) {
		fputs("  ", stderr);
		quote_c_style(pair.offers[i].path, NULL, stderr, 0);
		fputc('\n', stderr);
	}
	fprintf(stderr, "Invitation TCP port %u, data TCP port %u.\n",
		o->port ? o->port : XI_DEFAULT_INVITE_PORT, data_port);
	rc = xi_offer(invite_interface(o), o->port ? o->port : XI_DEFAULT_INVITE_PORT,
		      data_port, pair.base.name, pair.base.workspace, pair.origin, !o->code, accept_pair, &pair);
	if (!rc) {
		fprintf(stderr, "Paired with %s. Serving authorized content; Ctrl-C to stop.\n", pair.source);
		rc = xp_serve(ctx, fd);
	}
out:
	if (fd >= 0)
		close(fd);
	free(pair.offers);
	return rc;
}

/* Probe without opening the vault, allocating an identity, or importing a
 * profile. Plain git clone gets this far only in an interactive terminal. */
struct origin_discovery {
	int queried, result;
};

static void report_discovery_error(void)
{
	error("cannot read XFile publisher records from origin; check this checkout's origin configuration, network and noninteractive Git credentials");
}

static int select_source(const struct options *o, const unsigned char origin[32],
			 int paired, const struct origin_discovery *discovery,
			 char endpoint[XP_ENDPOINT], char advertised[XP_ALIAS], int *proceed)
{
	struct xi_candidate hosts[XI_MAX];
	size_t i, displayed = 0, index[XI_MAX], found;
	char line[48], *end;
	unsigned long pick;
	*proceed = 0;
	if (o->connect) {
		if (strlen(o->connect) >= XP_ENDPOINT)
			return 2;
		xsnprintf(endpoint, XP_ENDPOINT, "%s", o->connect);
		*proceed = 1;
		return 0;
	}
	found = xi_discover(invite_interface(o), origin, hosts);
	for (i = 0; i < found; i++) {
		if (o->host && strcmp(o->host, hosts[i].name))
			continue;
		index[displayed++] = i;
		fprintf(stderr, "%zu  %s  %s (invitation)\n", displayed, hosts[i].name, hosts[i].endpoint);
	}
	if (!displayed) {
		*proceed = paired;
		if (!paired && !o->after_clone) {
			if (discovery->queried) {
				if (discovery->result) {
					report_discovery_error();
					return discovery->result;
				}
				error("origin has no XFile publisher records and no local invitation was found; run git xfile link on the publishing device for this same origin and keep it online");
				return 5;
			}
			fputs("No matching XFile invitation. Start git xfile invite on the publisher, or use --connect.\n", stderr);
			return 5;
		}
		return 0;
	}
	if (paired)
		fputs("p  Browse previously paired devices\n", stderr);
	fputs("Select invitation number (Enter to skip): ", stderr);
	fflush(stderr);
	if (!fgets(line, sizeof(line), stdin) || !strcmp(line, "\n"))
		return 0;
	if (paired && !strcmp(line, "p\n")) {
		*proceed = 1;
		return 0;
	}
	errno = 0;
	pick = strtoul(line, &end, 10);
	if (errno || end == line || strcmp(end, "\n") || !pick || pick > displayed)
		return 2;
	xsnprintf(endpoint, XP_ENDPOINT, "%s", hosts[index[pick - 1]].endpoint);
	xsnprintf(advertised, XP_ALIAS, "%s", hosts[index[pick - 1]].name);
	*proceed = 1;
	return 0;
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
	if (!strcmp(op, "invite"))
		return invite(r, ctx, o, path);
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
		if (!rc && o->interactive)
			return xp_pick_fetch(&download, o->host, o->sealed, lock_apply_index, &apply);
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

static int link_settings(const char *key, const char *value,
			 const struct config_context *ctx UNUSED, void *data)
{
	struct xh_config *cfg = data;
	if (!strcmp(key, "xfile.linkdirect"))
		cfg->relay_only = !git_config_bool(key, value);
	else if (cfg->git_routes && !strcmp(key, "xfile.stun")) {
		if (!value || !*value || strlen(value) >= sizeof(cfg->stun))
			die("invalid protected xfile.stun endpoint");
		xsnprintf(cfg->stun, sizeof(cfg->stun), "%s", value);
	} else if (cfg->git_routes && !strcmp(key, "xfile.alloweddevice")) {
		if (!value || cfg->nr_allowed >= ARRAY_SIZE(cfg->allowed) ||
		    xp_decode_hex(value, cfg->allowed[cfg->nr_allowed], 32))
			die("invalid protected xfile.allowedDevice public key");
		cfg->nr_allowed++;
	}
	return 0;
}

/* A command-line recipient may narrow an administrator's admission policy.
 * Resolve aliases only through the profile already paired with this checkout. */
static int link_recipient(struct xh_config *cfg, const char *root, const char *to)
{
	unsigned char key[32];
	if (xp_decode_hex(to, key, sizeof(key)) &&
	    (xp_check_root(root) || xp_peer_key(to, key))) {
		error("unknown recipient: use the full public ID from 'git xfile id' or a paired alias");
		return 4;
	}
	/* Check that the ID can take part in a device handshake. */
	{
		unsigned char secret[32], self[32], shared[32];
		int rc;
		if (xp_load_secret(secret)) {
			xf_wipe(secret, sizeof(secret));
			error("cannot unlock this device's identity to verify the recipient");
			return 4;
		}
		xf_public(self, secret);
		rc = !memcmp(self, key, sizeof(self)) || xf_x25519(shared, secret, key);
		xf_wipe(secret, sizeof(secret));
		xf_wipe(shared, sizeof(shared));
		if (rc) {
			error("use the full public ID of a different device");
			return 4;
		}
	}
	if (cfg->nr_allowed) {
		size_t i;
		for (i = 0; i < cfg->nr_allowed; i++)
			if (!memcmp(cfg->allowed[i], key, sizeof(key)))
				break;
		if (i == cfg->nr_allowed) {
			error("recipient is excluded by xfile.allowedDevice");
			return 4;
		}
	}
	memcpy(cfg->allowed[0], key, sizeof(key));
	cfg->nr_allowed = 1;
	return 0;
}

static int link_backend(const char *key, const char *value,
			const struct config_context *context UNUSED, void *data)
{
	int *use_coordinator = data;
	if (!strcmp(key, "xfile.linkbackend")) {
		if (!value || (strcmp(value, "git") && strcmp(value, "coordinator")))
			die("xfile.linkBackend must be git or coordinator");
		*use_coordinator = !strcmp(value, "coordinator");
	}
	return 0;
}

static int link_binding(struct repository *r, const char *record,
			const struct xh_config *cfg, int create)
{
	unsigned char digest[32], stored[32];
	int rc = local_record(r, record, 0, NULL, stored);
	if (!create && rc == 5)
		return 0;
	if ((rc && rc != 5) || !cfg || binding_digest(r, cfg->workspace, digest))
		return 4;
	return local_record(r, record, create, digest, stored);
}

static int link_clone(struct repository *r, struct xv_ctx *ctx,
		      const struct xh_config *cfg, const struct options *o)
{
	struct xh_node nodes[XP_MAX_PEERS];
	struct apply_index apply = { .repo = r, .lock = LOCK_INIT };
	struct xv_transfer transfer = { .release_guard = release_apply_index };
	size_t nr = 0;
	struct xg_remote remote = { .root = cfg->git_root, .url = cfg->git_origin };
	int rc = cfg->git_routes ?
		xb_lookup(&remote, cfg, cfg->stun[0] ? cfg->stun : NULL,
			  nodes, ARRAY_SIZE(nodes), &nr) : xh_list(cfg, nodes, &nr);
	if (rc)
		return rc;
	if (!nr) {
		if (!o->after_clone)
			fputs("xfile: no enrolled publisher online for this project\n", stderr);
		return o->after_clone ? 0 : 5;
	}
	rc = xv_begin_transfer(ctx, &transfer);
	if (!rc)
		rc = xp_link_clone(ctx, cfg, nodes, nr, o->host, o->dir, o->file, o->all,
				   o->sealed, lock_apply_index, &apply);
	if (rc == 5 && cfg->git_routes)
		fputs("XFile transfer unavailable: check the selected scope and whether either peer can receive TCP. Git origin carries discovery records only.\n", stderr);
	release_apply_index(&apply);
	if (cfg->git_routes)
		for (size_t i = 0; i < nr; i++)
			xb_clear_node(nodes + i);
	xf_wipe(nodes, sizeof(nodes));
	ctx->transfer = NULL;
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
	char endpoint[XP_ENDPOINT] = { 0 };
	unsigned char origin[32];
	struct pairing pair = { .repo = repo, .ctx = &ctx };
	struct origin_discovery discovery = { 0 };
	struct xh_config hub = { 0 }, git_cfg = { .git_routes = 1 };
	const struct xh_config *active;
	int coordinator = 0, enrolled = 0;
	int rc, clone, inviting, linking, managed = 0, git_link = 0;
#endif
	if (argc == 2 && !strcmp(argv[1], "--version")) {
		puts("git xfile 1.4-dev.7");
		return 0;
	}
	if (argc <= 1 || (argc == 2 && !strcmp(argv[1], "-h"))) {
		if (argc == 2)
			printf("%s\n\n", xfile_usage);
		puts(xfile_quick_help);
		return argc <= 1 ? 2 : 0;
	}
	if (argc == 2 && !strcmp(argv[1], "id")) {
		const char *identity[] = { "xfile--service", "identity", "show", NULL };
		return cmd_xfile_service(3, identity, prefix, repo);
	}
	if (argc == 2 && !strcmp(argv[1], "--help-all")) {
		printf("%s\n\n%s\n", xfile_usage, xfile_link_help);
		return 0;
	}
#ifdef _WIN32
	return error("native Windows XFile transfers are unavailable; run the XFile-enabled Linux Git in a WSL 2 distribution and its Linux working tree");
#else
	rc = parse_args(argc, argv, &o);
	if (rc)
		return report_result(rc);
	clone = !strcmp(argv[1], "clone");
	inviting = !strcmp(argv[1], "invite");
	linking = !strcmp(argv[1], "link");
	if (!o.stop && repo && repo_get_work_tree(repo) && !project_origin(repo, origin)) {
		unsigned char previous[32];
		git_protected_config(link_backend, &coordinator);
		/* A dormant enrollment is irrelevant to Git discovery. When the
		 * checkout has a coordinator binding, still verify it before use. */
		if (coordinator || o.after_clone ||
		    local_record(repo, "xfile-link-binding", 0, NULL, previous) != 5) {
			rc = xl_project(origin, repo_get_work_tree(repo), &hub);
			if (rc != 0 && rc != 5) {
				if (rc == 4)
					error("cannot read the trusted XFile coordinator enrollment for this checkout");
				goto out;
			}
			enrolled = !rc;
		}
		managed = enrolled && (coordinator || o.after_clone);
		memcpy(git_cfg.workspace, origin, sizeof(git_cfg.workspace));
		git_cfg.git_root = repo_get_work_tree(repo);
		if (repo_config_get_string_tmp(repo, "remote.origin.url", &git_cfg.git_origin)) {
			rc = 4;
			goto out;
		}
		if (managed)
			git_protected_config(link_settings, &hub);
		else if (!coordinator && linking)
			git_link = 1;
		else if (!coordinator && clone && !o.after_clone && !o.name &&
			 (!o.file || (xp_check_root(git_cfg.git_root) &&
			  local_record(repo, "xfile-binding", 0, NULL, previous) == 5)) &&
			 !o.connect && !o.code && !o.iface) {
			struct xg_remote r = { .root = git_cfg.git_root, .url = git_cfg.git_origin };
			unsigned char stored[32];
			size_t nr = 0;
			struct xg_ref records[XP_MAX_PEERS];
			int bound = !local_record(repo, "xfile-git-binding", 0, NULL, stored);
			int paired = !xp_check_root(git_cfg.git_root);
			/* A user opening the interactive picker may be upgrading a
			 * paired checkout. Its old profile must not hide Git offers.
			 * Keep offline, noninteractive paired retrieval on its original path. */
			if (o.all || bound || can_prompt() || !paired) {
				rc = xg_list(&r, "refs/xfile/v6/offers/", records, ARRAY_SIZE(records), &nr);
				discovery.queried = 1;
				discovery.result = rc;
				if (rc && ((o.dir && !paired) || o.file || o.all || bound || !can_prompt())) {
					report_discovery_error();
					goto out;
				}
				git_link = !rc && nr;
				if (!git_link && ((o.dir && !paired) || o.file || o.all || bound || !can_prompt())) {
					error("origin has no XFile publisher records; run git xfile link on the source and keep it online");
					rc = 5;
					goto out;
				}
			}
		}
		if (git_link)
			git_protected_config(link_settings, &git_cfg);
	}
	active = git_link ? &git_cfg : &hub;
	if (linking && o.file && !git_link) {
		error("directed file links require Git-origin discovery");
		rc = 4;
		goto out;
	}
	if ((linking && !o.stop && !managed && !git_link) ||
	    (clone && o.all && !managed && !git_link)) {
		error(coordinator ? "no trusted XFile coordinator enrollment for this project" :
			"this checkout needs an origin for XFile rendezvous");
		rc = 4;
		goto out;
	}
	if (o.after_clone && managed) {
		const char *hex = getenv("GIT_XFILE_CLONE_ORIGIN_HASH");
		unsigned char original[32];
		if (!can_prompt() || !hex || xp_decode_hex(hex, original, 32) ||
		    memcmp(original, origin, 32)) {
			rc = 0;
			goto out;
		}
	}
	if (inviting && !can_prompt())
		return report_result(2);
	if (clone && ((!managed && !git_link) || o.connect || o.code || o.iface || o.name) && !o.dir && !o.file &&
	    (o.interactive || o.connect || o.name || o.iface || o.code || can_prompt())) {
		int proceed = 0;
		int paired = repo && repo_get_work_tree(repo) && !xp_check_root(repo_get_work_tree(repo));
		if (!can_prompt())
			return report_result(o.after_clone ? 0 : 2);
		o.interactive = 1;
		rc = project_origin(repo, origin);
		if (rc == 4 && !paired && !o.after_clone)
			error("no usable remote.origin.url for Git-backed XFile discovery");
		if (o.after_clone) {
			unsigned char original[32];
			const char *hex = getenv("GIT_XFILE_CLONE_ORIGIN_HASH");
			if (rc || !hex || xp_decode_hex(hex, original, sizeof(original)) ||
			    memcmp(original, origin, sizeof(origin)))
				return 0;
		}
		if (rc && !o.connect && paired) {
			/* Legacy profiles can pair worktrees without a Git remote. */
			proceed = 1;
			rc = 0;
		} else if (!rc)
			rc = select_source(&o, origin, paired, &discovery, endpoint, pair.advertised, &proceed);
		if (rc || !proceed)
			return report_result(rc);
	}
	if ((inviting || linking) && (o.dir || o.file) &&
	    !(path = item_path(prefix, o.dir ? o.dir : o.file, 1)))
		return report_result(2);
	if (o.path && !(path = item_path(prefix, o.path, !strcmp(argv[1], "del"))))
		return report_result(2);
	rc = context(repo, &ctx, &store, &root, strcmp(argv[1], "list") || o.available,
		     !o.available && !o.recipients && !o.delegates && strcmp(argv[1], "clone"));
	if (!rc && linking && o.stop) {
		rc = xl_stop(&ctx);
		goto out;
	}
	if (!rc) {
		rc = link_binding(repo, "xfile-link-binding", enrolled ? &hub : NULL, 0);
		if (rc == 4)
			error("cannot verify this checkout's saved XFile coordinator binding against its enrollment and origin");
	}
	if (!rc) {
		rc = link_binding(repo, "xfile-git-binding", git_cfg.git_origin ? &git_cfg : NULL, 0);
		if (rc == 4)
			error("cannot verify this checkout's saved XFile Git binding against its current origin");
	}
	if (!rc && linking && o.file)
		rc = link_recipient(&git_cfg, ctx.root, o.to[0]);
	if (!rc && (linking || ((managed || git_link) && clone && (!o.file || git_link) &&
	    !o.connect && !o.code && !o.iface && !o.name))) {
		rc = binding(repo, &ctx, 0);
		if (rc == 4)
			error("cannot verify this checkout's legacy pairing profile and origin against its saved binding");
		if (!rc)
			rc = link_binding(repo, git_link ? "xfile-git-binding" : "xfile-link-binding", active, 1);
		if (!rc && linking)
			rc = xl_publish(&ctx, active, o.name, path, !!o.file, o.all, o.auto_scope, o.foreground);
		else if (!rc)
			rc = link_clone(repo, &ctx, active, &o);
		goto out;
	}
	if (!rc && endpoint[0]) {
		rc = xp_pair_prepare(ctx.root, o.name, DEFAULT_LISTEN, NULL, &pair.base);
		if (!rc && o.name && strcmp(o.name, pair.base.name))
			rc = 3;
		if (!rc) {
			memcpy(pair.origin, origin, sizeof(origin));
			rc = xi_join(endpoint, pair.base.name, origin, !o.code,
					     check_pair, accept_pair, &pair);
		}
		if (!rc)
			o.host = pair.source;
	}
	if (!rc && (o.available || clone || !strcmp(argv[1], "add")))
		rc = binding(repo, &ctx, o.available || o.recipients || o.delegates || !strcmp(argv[1], "clone"));
	if (rc == 5 && !strcmp(argv[1], "list") && !o.available) {
		if (o.json)
			puts("[]");
		rc = 0;
	} else if (!rc)
		rc = execute(repo, &ctx, argv[1], &o, path);
out:
	xf_wipe(&git_cfg, sizeof(git_cfg));
	free(path);
	xf_wipe(&hub, sizeof(hub));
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
	(void)prefix;
	(void)repo;
	return error("native Windows XFile device services are unavailable; use the XFile-enabled Linux Git in the same WSL 2 distribution as the working tree");
#else
	if (!strcmp(argv[1], "hub")) {
		rc = device_paths(repo, &store);
		if (!rc)
			rc = prepare_device(repo, 0);
		if (!rc)
			rc = xl_admin(argc - 2, argv + 2, repo ? repo_get_work_tree(repo) : NULL);
		goto done;
	}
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
