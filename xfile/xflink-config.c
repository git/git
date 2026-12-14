/* SPDX-License-Identifier: GPL-2.0-only */
/* Enrollment is a private account operation. Nothing in a checkout chooses
 * a server pin, introduces a credential, or changes an enrollment. */
#include "git-compat-util.h"
#include "abspath.h"
#include "lockfile.h"
#include "path.h"
#include "strbuf.h"
#include "xflink-config.h"
#include <sys/file.h>

#define BUNDLE_MAX 1024
struct enrollment {
	unsigned char origin[32];
	struct xh_config cfg;
};

static int private_read(const char *path, void *buf, size_t cap, size_t *len)
{
	struct stat st;
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	int rc = 4;
	if (fd < 0)
		return errno == ENOENT ? 5 : 4;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) &&
	    st.st_uid == geteuid() && st.st_nlink == 1 && !(st.st_mode & 077) &&
	    st.st_size > 0 && (uintmax_t)st.st_size < cap &&
	    read_in_full(fd, buf, (size_t)st.st_size + 1) == st.st_size) {
		*len = (size_t)st.st_size;
		rc = 0;
	}
	close(fd);
	return rc;
}

static int create_record(const char *path, const void *data, size_t len)
{
	struct lock_file lk = LOCK_INIT;
	struct stat st;
	int rc = 7, fd = hold_lock_file_for_update_timeout(&lk, path, LOCK_NO_DEREF, 3000);
	if (fd < 0)
		return 7;
	if (!lstat(path, &st))
		rc = 3;
	else if (errno == ENOENT && !fchmod(fd, 0600) &&
		 write_in_full(fd, data, len) == (ssize_t)len && !fsync(fd) &&
		 !commit_lock_file(&lk))
		rc = 0;
	rollback_lock_file(&lk);
	return rc;
}

static int valid_endpoint(const char *s)
{
	char host[XP_ENDPOINT], port[6];
	return strlen(s) < XP_ENDPOINT && starts_with(s, "tcp:") &&
		!xp_endpoint(s, host, sizeof(host), port);
}

static void bundle_text(const struct enrollment *e, char text[BUNDLE_MAX])
{
	char origin[65], server[65], workspace[33], token[65];
	xp_hex(e->origin, 32, origin);
	xp_hex(e->cfg.server, 32, server);
	xp_hex(e->cfg.workspace, 16, workspace);
	xp_hex(e->cfg.token, 32, token);
	xsnprintf(text, BUNDLE_MAX,
		  "xfile-link-v1\norigin %s\nendpoint %s\nserver %s\nworkspace %s\ntoken %s\n",
		  origin, e->cfg.endpoint, server, workspace, token);
	xf_wipe(token, sizeof(token));
}

static int parse_bundle(char *text, size_t len, struct enrollment *e)
{
	char *line, *next = text;
	const char *v;
	if (memchr(text, 0, len) || !len || text[len-1] != '\n')
		return 4;
	text[len] = 0;
	line = strsep(&next, "\n");
	if (strcmp(line, "xfile-link-v1"))
		return 4;
	line = strsep(&next, "\n");
	if (!line || !skip_prefix(line, "origin ", &v) || xp_decode_hex(v, e->origin, 32))
		return 4;
	line = strsep(&next, "\n");
	if (!line || !skip_prefix(line, "endpoint ", &v) || !valid_endpoint(v))
		return 4;
	xsnprintf(e->cfg.endpoint, sizeof(e->cfg.endpoint), "%s", v);
	line = strsep(&next, "\n");
	if (!line || !skip_prefix(line, "server ", &v) || xp_decode_hex(v, e->cfg.server, 32))
		return 4;
	line = strsep(&next, "\n");
	if (!line || !skip_prefix(line, "workspace ", &v) || xp_decode_hex(v, e->cfg.workspace, 16))
		return 4;
	line = strsep(&next, "\n");
	return !line || !skip_prefix(line, "token ", &v) || xp_decode_hex(v, e->cfg.token, 32) ||
		!next || *next ? 4 : 0;
}

static int record_path(const unsigned char *origin, char path[XV_PATH])
{
	char home[XV_PATH], hex[65];
	struct stat st;
	const char *leaf = "hub-admin-v1";
	if (xp_state_path(home))
		return 4;
	if (lstat(home, &st))
		return errno == ENOENT ? 5 : 4;
	if (xp_home(home))
		return 4;
	if (origin) {
		xp_hex(origin, 32, hex);
		leaf = hex;
	}
	return snprintf(path, XV_PATH, "%s/link-%s", home, leaf) >= XV_PATH ? 4 : 0;
}

/* The portable export contains a bearer secret and is always mode 0600.
 * Its local copy (including the coordinator's) is sealed under the device
 * wrapping key. Bind the local filename to prevent record substitution. */
static int saved(const unsigned char *origin, struct enrollment *e, int write_record)
{
	char path[XV_PATH], text[BUNDLE_MAX];
	unsigned char wrap[32], raw[12 + BUNDLE_MAX + 16];
	size_t len = 0;
	int rc = record_path(origin, path);
	const char *domain;
	if (rc)
		return rc;
	domain = strrchr(path, '/') + 1;
	if (!write_record && (rc = private_read(path, raw, sizeof(raw), &len)))
		return rc;
	if (xp_wrap(wrap))
		return 4;
	if (write_record) {
		bundle_text(e, text);
		len = strlen(text);
		rc = xf_random(raw, 12) ||
			xf_seal(wrap, raw, domain, strlen(domain), text, len, raw+12, raw+12+len) ?
			7 : create_record(path, raw, len+28);
	} else if (len <= 28 || xf_open(wrap, raw, domain, strlen(domain),
					raw+12, len-28, raw+len-16, text))
		rc = 4;
	else
		rc = parse_bundle(text, len-28, e);
	xf_wipe(wrap, sizeof(wrap));
	xf_wipe(text, sizeof(text));
	xf_wipe(raw, sizeof(raw));
	return rc;
}

static int bundle_path_ok(const char *file, const char *worktree)
{
	struct strbuf path = STRBUF_INIT, tree = STRBUF_INIT;
	int ok = 0;
	if (!file || !is_absolute_path(file) || !strbuf_realpath_forgiving(&path, file, 0))
		goto out;
	if (worktree && (!strbuf_realpath(&tree, worktree, 0) ||
			 (!strncmp(tree.buf, path.buf, tree.len) &&
			  (!path.buf[tree.len] || path.buf[tree.len] == '/'))))
		goto out;
	ok = 1;
out:
	strbuf_release(&path);
	strbuf_release(&tree);
	return ok;
}

/* A device-management system can stage the private enrollment at the
 * standard Git configuration location. A new user then runs only link or
 * clone. No path in repository-local Git config is considered here. */
static int staged(const unsigned char origin[32], const char *worktree, struct enrollment *e)
{
	char hex[65], text[BUNDLE_MAX];
	char *dir = xdg_config_home("xfile"), *file;
	struct stat st;
	int rc;
	size_t len;
	if (!dir)
		return 5;
	xp_hex(origin, 32, hex);
	file = xstrfmt("%s/%s.bundle", dir, hex);
	if (lstat(file, &st)) {
		rc = errno == ENOENT ? 5 : 4;
	} else if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
		   (st.st_mode & 077) || !bundle_path_ok(file, worktree)) {
		rc = 4;
	} else {
		rc = private_read(file, text, sizeof(text), &len);
		if (!rc)
			rc = parse_bundle(text, len, e);
	}
	free(dir);
	free(file);
	xf_wipe(text, sizeof(text));
	return rc;
}

int xl_project(const unsigned char origin[32], const char *worktree, struct xh_config *out)
{
	struct enrollment e = { 0 };
	int rc = saved(origin, &e, 0);
	if (rc == 5)
		rc = staged(origin, worktree, &e);
	if (!rc && memcmp(origin, e.origin, 32))
		rc = 4;
	if (!rc)
		*out = e.cfg;
	xf_wipe(&e, sizeof(e));
	return rc;
}

static int same_enrollment(const struct enrollment *a, const struct enrollment *b)
{
	return !memcmp(a->origin, b->origin, 32) && !strcmp(a->cfg.endpoint, b->cfg.endpoint) &&
		!memcmp(a->cfg.workspace, b->cfg.workspace, 16) &&
		!memcmp(a->cfg.server, b->cfg.server, 32) &&
		!memcmp(a->cfg.token, b->cfg.token, 32);
}

static int read_bundle(const char *path, struct enrollment *e)
{
	char text[BUNDLE_MAX];
	size_t len;
	int rc = private_read(path, text, sizeof(text), &len);
	if (!rc)
		rc = parse_bundle(text, len, e);
	xf_wipe(text, sizeof(text));
	return rc;
}

static int enroll(const char *bundle)
{
	struct enrollment e = { 0 }, old = { 0 };
	int rc = read_bundle(bundle, &e);
	if (!rc) {
		rc = saved(e.origin, &e, 1);
		if (rc == 3) {
			rc = saved(e.origin, &old, 0);
			if (!rc && !same_enrollment(&old, &e))
				rc = 3;
		}
	}
	xf_wipe(&e, sizeof(e));
	xf_wipe(&old, sizeof(old));
	return rc;
}

static int export_bundle(const char *path, struct enrollment *e)
{
	char text[BUNDLE_MAX];
	int rc;
	if (xf_random(e->cfg.workspace, 16) || xf_random(e->cfg.token, 32))
		return 7;
	bundle_text(e, text);
	rc = create_record(path, text, strlen(text));
	xf_wipe(text, sizeof(text));
	return rc;
}

static int init_hub(const char *origin, const char *endpoint, const char *bundle)
{
	char home[XV_PATH], hex[65];
	unsigned char secret[32], pub[32], project[32], verifier[32];
	struct enrollment admin = { 0 }, fresh = { 0 };
	int dir = -1, rc = 4, exists;
	if (xp_home(home) || xp_load_secret(secret))
		goto done;
	xf_public(pub, secret);
	xf_sha256(origin, strlen(origin), project);
	dir = open(home, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
	if (dir < 0 || flock(dir, LOCK_EX))
		goto done;
	rc = saved(NULL, &admin, 0);
	if (rc && rc != 5)
		goto done;
	exists = !rc;

	/* Export first. If interrupted before recording server state, the
	 * same privately owned export safely completes initialization. */
	rc = read_bundle(bundle, &fresh);
	if (rc == 5) {
		if (exists) {
			error("coordinator already initialized; distribute the original enrollment bundle");
			rc = 3;
			goto done;
		}
		memcpy(fresh.origin, project, 32);
		memcpy(fresh.cfg.server, pub, 32);
		xsnprintf(fresh.cfg.endpoint, sizeof(fresh.cfg.endpoint), "%s", endpoint);
		rc = export_bundle(bundle, &fresh);
	}
	if (rc)
		goto done;
	if (memcmp(fresh.origin, project, 32) || memcmp(fresh.cfg.server, pub, 32) ||
	    strcmp(endpoint, fresh.cfg.endpoint)) {
		rc = 3;
		goto done;
	}
	xh_admission(fresh.cfg.token, verifier);
	memcpy(fresh.cfg.token, verifier, 32);
	rc = exists ? (same_enrollment(&admin, &fresh) ? 0 : 3) : saved(NULL, &fresh, 1);
	if (!rc) {
		xp_hex(project, sizeof(project), hex);
		printf("Managed enrollment filename: %s.bundle\n", hex);
	}
done:
	if (dir >= 0)
		close(dir);
	xf_wipe(secret, sizeof(secret));
	xf_wipe(verifier, sizeof(verifier));
	xf_wipe(&admin, sizeof(admin));
	xf_wipe(&fresh, sizeof(fresh));
	return rc;
}

static int run_hub(const char *listen)
{
	struct enrollment admin = { 0 };
	unsigned char secret[32], pub[32];
	int rc = saved(NULL, &admin, 0);
	if (!rc)
		rc = xp_load_secret(secret);
	if (!rc) {
		xf_public(pub, secret);
		rc = memcmp(pub, admin.cfg.server, 32) ? 4 :
			xh_run(listen, secret, admin.cfg.token, admin.cfg.workspace);
	}
	xf_wipe(&admin, sizeof(admin));
	xf_wipe(secret, sizeof(secret));
	return rc;
}

int xl_admin(int argc, const char **argv, const char *worktree)
{
	const char *bundle = NULL, *endpoint = NULL, *origin = NULL, *listen = NULL;
	int i;
	if (!argc)
		return 2;
	for (i = 1; i < argc; i++) {
		if ((!bundle && skip_prefix(argv[i], "--bundle=", &bundle)) ||
		    (!endpoint && skip_prefix(argv[i], "--endpoint=", &endpoint)) ||
		    (!origin && skip_prefix(argv[i], "--origin=", &origin)) ||
		    (!listen && skip_prefix(argv[i], "--listen=", &listen)))
			continue;
		return 2;
	}
	if (!strcmp(argv[0], "run") && argc == 2 && listen && valid_endpoint(listen))
		return run_hub(listen);
	if (!bundle_path_ok(bundle, worktree))
		return 2;
	if (!strcmp(argv[0], "init") && argc == 4 && origin && *origin &&
	    endpoint && valid_endpoint(endpoint))
		return init_hub(origin, endpoint, bundle);
	if (!strcmp(argv[0], "enroll") && argc == 2)
		return enroll(bundle);
	return 2;
}
