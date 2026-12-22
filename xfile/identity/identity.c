#include "git-compat-util.h"
#include "abspath.h"
#include "config.h"
#include "lockfile.h"
#include "path.h"
#include "repository.h"
#include "strbuf.h"
#include "xfile/core/core.h"
#include "xfile/identity/identity.h"
#include "xfile/identity/profile.h"
#include "xfile/crypto/xfcrypto.h"

static int same_or_below(const char *path, const char *root)
{
	size_t n = strlen(root);
	return !strncmp(path, root, n) && (path[n] == '/' || !path[n] || (n == 1 && root[0] == '/'));
}

/* A worktree can be removed and another repository cloned at the same path.
 * Keep its random local instance outside every Git object and ref. Use a
 * separate domain-bound digest for the workspace profile and exact origin. */
int xfile_local_record(struct repository *r, const char *name, int create,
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
		    st.st_nlink != 1 || (st.st_mode & 022) || st.st_size != 32)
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

int xfile_check_binding(struct repository *r, const char *root, int network)
{
	unsigned char workspace[16], digest[32], stored[32];
	int rc;
	if (!network) {
		rc = xfile_local_record(r, "xfile-binding", 0, NULL, stored);
		if (rc == 5)
			return 0;
		if (rc)
			return rc;
	}
	if (xp_workspace(root, workspace) || binding_digest(r, workspace, digest))
		return 4;
	return xfile_local_record(r, "xfile-binding", network, digest, stored);
}

/* Check all effective locations before creating even the first credential.
 * An external vault never makes it safe to put the identity in a checkout. */
static int overlaps_dir(const char *a, const char *b)
{
	return same_or_below(a, b) || same_or_below(b, a);
}

int xfile_device_paths(struct repository *r, struct strbuf *store)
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
	if (!strbuf_realpath_forgiving(&unlock, key, 0) ||
	    overlaps_dir(unlock.buf, state.buf) ||
	    overlaps_dir(unlock.buf, vault.buf))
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
			    overlaps_dir(unlock.buf, boundary.buf))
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

int xfile_prepare_device(struct repository *r, int legacy_local)
{
	unsigned char instance[32];
	int rc = r ? xfile_local_record(r, "xfile-instance", 0, NULL, instance) : 5;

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

int xfile_link_binding(struct repository *r, const char *record,
			const unsigned char *workspace, int create)
{
	unsigned char digest[32], stored[32];
	int rc = xfile_local_record(r, record, 0, NULL, stored);
	if (!create && rc == 5)
		return 0;
	if ((rc && rc != 5) || !workspace || binding_digest(r, workspace, digest))
		return 4;
	return xfile_local_record(r, record, create, digest, stored);
}

int xfile_device_action(struct repository *repo, enum xfile_device_action action,
			const char *path)
{
	struct strbuf store = STRBUF_INIT;
	int rc;

	if ((action == XFILE_IMPORT_PROFILE || action == XFILE_CHECK_PROFILE) && !path)
		return 2;

	rc = xfile_device_paths(repo, &store);
	strbuf_release(&store);
	if (rc)
		return rc;

	rc = xfile_prepare_device(repo, 0);
	if (rc)
		return rc;
	switch (action) {
	case XFILE_SHOW_IDENTITY:
		return xp_ident(0);
	case XFILE_CHECK_PROFILE:
	case XFILE_IMPORT_PROFILE:
		return xp_config(path, action == XFILE_IMPORT_PROFILE);
	default:
		return 2;
	}
}

static int resolve_keys(const struct xp_profile *profile,
			const char *const *names, size_t nr,
			unsigned char keys[][32])
{
	size_t i, j;

	for (i = 0; i < nr; i++) {
		if (!names[i] || !*names[i])
			return XFILE_INVALID;
		for (j = 0; j < profile->count; j++)
			if (!strcmp(names[i], profile->nodes[j].alias))
				break;
		if (j == profile->count)
			return XFILE_IDENTITY;
		memcpy(keys[i], profile->nodes[j].pub, 32);
		for (j = 0; j < i; j++)
			if (!memcmp(keys[i], keys[j], 32))
				return XFILE_INVALID;
	}
	return 0;
}

int xfile_resolve_grants(struct repository *repo, const char *root,
			 const char *const *to, size_t nr, unsigned char acl[][32],
			 const char *const *via, size_t nvia, unsigned char delegates[][32])
{
	struct xp_profile profile;
	int rc;

	if (nr > XV_ACL || nvia > XV_ACL || (nr && (!to || !acl)) ||
	    (nvia && (!via || !delegates)))
		return XFILE_INVALID;
	if (!nr && !nvia)
		return xfile_check_binding(repo, root, 0);

	/* A concurrent import must not mix identities from two profiles. */
	if (xp_load_profile(&profile) || strcmp(root, profile.root))
		return XFILE_IDENTITY;
	rc = resolve_keys(&profile, to, nr, acl);
	if (!rc)
		rc = resolve_keys(&profile, via, nvia, delegates);
	if (rc)
		return rc;
	for (size_t i = 0; nr && i < nvia; i++) {
		size_t j;

		for (j = 0; j < nr; j++)
			if (!memcmp(delegates[i], acl[j], 32))
				break;
		if (j == nr)
			return XFILE_INVALID;
	}
	return xfile_link_binding(repo, "xfile-binding", profile.workspace, 1);
}
