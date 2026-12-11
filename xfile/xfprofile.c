#ifndef _GNU_SOURCE
# define _GNU_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
# define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
# define _XOPEN_SOURCE 700
#endif
#include "xfpair-store.h"
#include "xfkeychain.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <sys/un.h>
#include <arpa/inet.h>
#ifdef __linux__
# include <sys/syscall.h>
#endif
#define CFG_LIMIT (96 * 1024)

static int private_fd(int fd, int directory)
{
	struct stat sb;
	return fd >= 0 && !fstat(fd, &sb) && sb.st_uid == geteuid() &&
	       !(sb.st_mode & 077) && (directory ? S_ISDIR(sb.st_mode) : (S_ISREG(sb.st_mode) && sb.st_nlink == 1));
}
/* Use the same state location as dev.2, including on macOS. Path queries
 * do not create anything: the Git entry points check worktree containment
 * before the first device or vault write. */
static int user_path(char out[XV_PATH], const char *override, const char *suffix)
{
	const char *base = getenv("HOME");
	int n;
	if (override)
		n = snprintf(out, XV_PATH, "%s", override);
	else if (base && base[0] == '/')
		n = snprintf(out, XV_PATH, "%s/%s", base, suffix);
	else
		return 4;
	return n > 1 && n < XV_PATH && out[0] == '/' ? 0 : 4;
}

int xp_home(char out[XV_PATH])
{
	char resolved[XV_PATH];
	struct stat sb;
	int fd, rc = 4;
	if (xp_state_path(out) || !realpath(out, resolved) || strcmp(out, resolved))
		return 4;
	fd = open(out, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0) {
		if (!fstat(fd, &sb) && sb.st_uid == geteuid() && (sb.st_mode & 07777) == 0700)
			rc = 0;
		close(fd);
	}
	return rc;
}

/* Only use existing directories owned by this account and not writable by
 * other users. Check the path before creating children through it. */
static int safe_parent(const char *path)
{
	char real[XV_PATH];
	struct stat sb;
	return realpath(path, real) && !strcmp(path, real) && !lstat(path, &sb) &&
	       S_ISDIR(sb.st_mode) && sb.st_uid == geteuid() && !(sb.st_mode & 022);
}

static int presence(const char *path)
{
	struct stat sb;
	if (!lstat(path, &sb))
		return 1;
	return errno == ENOENT ? 0 : -1;
}

/*
 * The dev.2 location remains authoritative if it exists. If both locations
 * are absent, inspect the existing parents before choosing where first use can
 * safely create a private directory. A permission error may hide old keys.
 * Lookup never creates state, changes ownership, or follows a dangling link
 * into a new location. The chosen private directory persists across commands.
 */
static int select_state_path(char out[XV_PATH])
{
	const char *base = getenv("HOME"), *override = getenv("XFILE_HOME");
	const char *parents[] = { ".local", ".local/state" };
	char alternate[XV_PATH], parent[XV_PATH];
	int primary_exists, alternate_exists, use_alternate = 0;
	size_t i;

	if (override)
		return user_path(out, override, NULL);
	if (user_path(out, NULL, ".local/state/git-xfile") ||
	    user_path(alternate, NULL, ".git-xfile-state"))
		return 4;
	primary_exists = presence(out);
	alternate_exists = presence(alternate);
	if (primary_exists < 0 || alternate_exists < 0)
		return 4;
	if (primary_exists && alternate_exists) {
		fputs("xfile: both default device state locations exist; select the original with XFILE_HOME\n", stderr);
		return 4;
	}
	if (primary_exists)
		return 0;
	if (!safe_parent(base))
		return 4;
	if (alternate_exists)
		use_alternate = 1;
	else {
		for (i = 0; i < sizeof(parents) / sizeof(parents[0]); i++) {
			struct stat sb;
			if (user_path(parent, NULL, parents[i]))
				return 4;
			if (lstat(parent, &sb)) {
				if (errno == ENOENT)
					break;
				return 4;
			}
			if (!S_ISDIR(sb.st_mode))
				return 4;
			if (!safe_parent(parent) || access(parent, W_OK | X_OK))
				use_alternate = 1;
		}
	}
	if (use_alternate)
		memcpy(out, alternate, strlen(alternate) + 1);
	return 0;
}

/* After checkout containment has been checked, a concurrent path change must
 * never redirect bootstrap, the vault or a forked worker to a different tree. */
static char command_state[XV_PATH];

int xp_state_path(char out[XV_PATH])
{
	if (select_state_path(out))
		return 4;
	return *command_state && strcmp(command_state, out) ? 4 : 0;
}

int xp_pin_state_path(char out[XV_PATH])
{
	if (xp_state_path(out))
		return 4;
	memcpy(command_state, out, strlen(out) + 1);
	return 0;
}

static int lock_directory(int dir)
{
	while (flock(dir, LOCK_EX))
		if (errno != EINTR)
			return -1;
	return 0;
}

static int make_private_dir(char *path)
{
	char *leaf = strrchr(path, '/');
	int parent, rc = 4;
	if (!leaf || leaf == path || !leaf[1])
		return 4;
	*leaf = 0;
	if (!safe_parent(path)) {
		*leaf = '/';
		return 4;
	}
	parent = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	*leaf++ = '/';
	if (parent < 0)
		return 4;
	if (!lock_directory(parent)) {
		if (!mkdirat(parent, leaf, 0700)) {
			/* mkdir honors even a umask which removes owner bits. Only
			 * adjust the new directory inside this trusted parent. */
			if (!fchmodat(parent, leaf, 0700, 0) && !fsync(parent))
				rc = 0;
		} else if (errno == EEXIST && safe_parent(path)) {
			rc = 0;
		}
	}
	close(parent);
	return rc;
}

static int init_home(void)
{
	char path[XV_PATH], *slash;
	const char *base = getenv("HOME");
	if (!xp_home(path))
		return 0;
	if (xp_state_path(path))
		return 4;
	if (!getenv("XFILE_HOME")) {
		if (!safe_parent(base))
			return 4;
		for (slash = path + strlen(base) + 1; (slash = strchr(slash, '/')); slash++) {
			*slash = 0;
			if (make_private_dir(path))
				return 4;
			*slash = '/';
		}
	}
	return make_private_dir(path) || xp_home(path) ? 4 : 0;
}
static int in_tree(const char *path, const char *root)
{
	size_t n = strlen(root);
	return !strncmp(path, root, n) && (!path[n] || path[n] == '/' || (n == 1 && root[0] == '/'));
}
static int read_exact(int fd, unsigned char *out, size_t n)
{
	unsigned char end;
	ssize_t k;
	while (n) {
		k = read(fd, out, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return 4;
		out += k;
		n -= (size_t)k;
	}
	do {
		k = read(fd, &end, 1);
	} while (k < 0 && errno == EINTR);
	return k != 0 ? 4 : 0;
}
enum wrap_backend { WRAP_FILE, WRAP_KEYCHAIN, WRAP_INVALID };

static enum wrap_backend wrap_backend(void)
{
	const char *value = getenv("XFILE_UNLOCK_BACKEND");
	char home[XV_PATH], path[XV_PATH];
	int n, exists;
	if (value) {
		if (!strcmp(value, "file"))
			return WRAP_FILE;
		if (!strcmp(value, "keychain") && xk_supported())
			return WRAP_KEYCHAIN;
		return WRAP_INVALID;
	}
	if (getenv("XFILE_UNLOCK_FILE"))
		return WRAP_FILE;
	if (xp_state_path(home))
		return WRAP_INVALID;
	n = snprintf(path, sizeof(path), "%s/keychain-id", home);
	if (n < 0 || n >= (int)sizeof(path) || (exists = presence(path)) < 0)
		return WRAP_INVALID;
	if (exists)
		return xk_supported() ? WRAP_KEYCHAIN : WRAP_INVALID;
	if (!xk_supported())
		return WRAP_FILE;
	if (user_path(path, NULL, ".xfile-device-unlock") || (exists = presence(path)) < 0)
		return WRAP_INVALID;
	return exists ? WRAP_FILE : WRAP_KEYCHAIN;
}

int xp_file_path(char out[XV_PATH])
{
	enum wrap_backend backend = wrap_backend();
	const char *file = getenv("XFILE_UNLOCK_FILE");
	out[0] = 0;
	if (backend == WRAP_INVALID)
		return 4;
	if (backend == WRAP_KEYCHAIN && !file)
		return 0;
	return user_path(out, file, ".xfile-device-unlock");
}

/* Read only the complete, private, single-link file owned by this account. */
static int raw_from_file(const char *home, unsigned char key[32])
{
	char path[XV_PATH], canonical[XV_PATH];
	struct stat sb;
	int fd, rc = 4;
	if (xp_file_path(path) || !*path || !realpath(path, canonical) ||
	    strcmp(canonical, path) || in_tree(canonical, home))
		return rc;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (private_fd(fd, 0) && !fstat(fd, &sb) && (sb.st_mode & 07777) == 0600)
		rc = read_exact(fd, key, 32);
	if (fd >= 0)
		close(fd);
	return rc;
}

static int derive_wrap(const unsigned char raw[32], unsigned char out[32])
{
	static const char domain[] = "git-xfile/3/local-wrap";
	return xf_hkdf(NULL, 0, raw, 32, domain, sizeof(domain)-1, out, 32) ? 4 : 0;
}
static int hex_digit(unsigned c)
{
	if (c >= '0' && c <= '9')
		return (int)(c - '0');
	if (c >= 'a' && c <= 'f')
		return (int)(c - 'a' + 10);
	if (c >= 'A' && c <= 'F')
		return (int)(c - 'A' + 10);
	return -1;
}
int xp_decode_hex(const char *str, unsigned char *out, size_t len)
{
	size_t i;
	if (strlen(str) != 2 * len)
		return -1;
	for (i = 0; i < len; i++) {
		int a = hex_digit((unsigned char)str[i * 2]), b = hex_digit((unsigned char)str[i * 2 + 1]);
		if (a < 0 || b < 0)
			return -1;
		out[i] = (unsigned char)(a * 16 + b);
	}
	return 0;
}
void xp_hex(const unsigned char *b, size_t len, char *out)
{
	static const char digits[] = "0123456789abcdef";
	size_t i;
	for (i = 0; i < len; i++) {
		out[i * 2] = digits[b[i] >> 4];
		out[i * 2 + 1] = digits[b[i] & 15];
	}
	out[len * 2] = 0;
}
static int write_all(int fd, const unsigned char *p, size_t n)
{
	while (n) {
		ssize_t k = write(fd, p, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		p += k;
		n -= (size_t)k;
	}
	return 0;
}
/* Publish a complete, single-link inode without replacing a concurrently
 * created destination. Linux and macOS keep that invariant even on a crash
 * between publishing the file and cleaning up the temporary name. */
static int publish_new(int dir, const char *tmp, const char *name)
{
#if defined(__linux__) && defined(SYS_renameat2)
	return (int)syscall(SYS_renameat2, dir, tmp, dir, name, 1U /* RENAME_NOREPLACE */);
#elif defined(__APPLE__)
	return renameatx_np(dir, tmp, dir, name, RENAME_EXCL);
#else
	return linkat(dir, tmp, dir, name, 0);
#endif
}

/* Directory is private, and installation is atomic. Initialization never
 * replaces an existing identity, including after concurrent initialization. */
static int write_private_at(int dir, const char *name, const void *buf, size_t n, int replace)
{
	const char *prefix = !strcmp(name, "identity") || !strcmp(name, "keychain-id") ?
			     ".xfile-init-" : ".xfile-";
	char tmp[32], hex[17];
	unsigned char rnd[8];
	int fd, rc = 7;
	if (xf_random(rnd, sizeof(rnd)))
		return 4;
	xp_hex(rnd, sizeof(rnd), hex);
	snprintf(tmp, sizeof(tmp), "%s%s", prefix, hex);
	fd = openat(dir, tmp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd >= 0) {
		int ok = !fchmod(fd, 0600) && !write_all(fd, buf, n) && !fsync(fd);
		if (close(fd))
			ok = 0;
		if (ok) {
			int r = replace ? renameat(dir, tmp, dir, name) : publish_new(dir, tmp, name);
			if (!r)
				rc = 0;
			else if (!replace && errno == EEXIST)
				rc = 3;
		}
		unlinkat(dir, tmp, 0);
		if (!rc && fsync(dir))
			rc = 7;
	}
	return rc;
}

static int write_private(const char *name, const void *buf, size_t n, int replace)
{
	char home[XV_PATH];
	int dir, rc = 4;
	if (xp_home(home))
		return 4;
	dir = open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (private_fd(dir, 1))
		rc = write_private_at(dir, name, buf, n, replace);
	if (dir >= 0)
		close(dir);
	return rc;
}
static int read_local(const char *name)
{
	char home[XV_PATH];
	int fd, dir;
	if (xp_home(home))
		return -1;
	dir = open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (!private_fd(dir, 1)) {
		if (dir >= 0)
			close(dir);
		return -1;
	}
	fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	close(dir);
	if (private_fd(fd, 0))
		return fd;
	if (fd >= 0)
		close(fd);
	return -1;
}
static const unsigned char identity_label[] = "xfile/3/identity";

/* A copy of this random public identifier can be backed up with XFILE_HOME.
 * Its Keychain item is access-controlled separately by macOS. */
static int account_name(int create, char account[33])
{
	unsigned char id[16];
	int fd, rc;
	if (create) {
		if (xf_random(id, sizeof(id)))
			return 4;
		rc = write_private("keychain-id", id, sizeof(id), 0);
		if (rc && rc != 3)
			return rc;
	}
	fd = read_local("keychain-id");
	if (fd < 0)
		return 4;
	rc = read_exact(fd, id, sizeof(id));
	close(fd);
	if (!rc)
		xp_hex(id, sizeof(id), account);
	return rc;
}

/* A process can stop before publishing its first identity or Keychain ID.
 * An unpublished temporary inode is not evidence of an established vault.
 * Never discard unfamiliar files or follow a temporary entry's symlink. */
static int init_temporary(int dir, const char *name)
{
	static const char prefix[] = ".xfile-init-";
	struct stat sb;
	const char *suffix;
	if (strncmp(name, prefix, sizeof(prefix) - 1))
		return 0;
	suffix = name + sizeof(prefix) - 1;
	return strlen(suffix) == 16 && strspn(suffix, "0123456789abcdef") == 16 &&
	       !fstatat(dir, name, &sb, AT_SYMLINK_NOFOLLOW) && S_ISREG(sb.st_mode) &&
	       sb.st_uid == geteuid() && !(sb.st_mode & 077) && sb.st_nlink == 1;
}

/* Missing keys must never be replaced for a previously initialized vault.
 * This also covers local-only use with encrypted items but no device identity. */
static int state_is_fresh(const char *home)
{
	struct dirent *entry;
	DIR *dir = opendir(home);
	int fresh = 1;
	if (!dir)
		return 0;
	for (;;) {
		errno = 0;
		entry = readdir(dir);
		if (!entry) {
			if (errno)
				fresh = 0;
			break;
		}
		if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") &&
		    strcmp(entry->d_name, "keychain-id") && !init_temporary(dirfd(dir), entry->d_name)) {
			fresh = 0;
			break;
		}
	}
	closedir(dir);
	return fresh;
}

int xp_wrap(unsigned char out[32])
{
	enum wrap_backend backend = wrap_backend();
	unsigned char key[32] = { 0 };
	char home[XV_PATH], account[33];
	int rc = 4;
	if (!xp_home(home)) {
		if (backend == WRAP_FILE)
			rc = raw_from_file(home, key);
		else if (backend == WRAP_KEYCHAIN && !getenv("XFILE_UNLOCK_FILE") &&
			 !account_name(0, account) && xk_read(account, key) == XK_OK)
			rc = 0;
	}
	if (!rc)
		rc = derive_wrap(key, out);
	xf_wipe(key, sizeof(key));
	return rc;
}

/* Never overwrite an existing or inaccessible Keychain item. */
static int prepare_keychain(const char *home)
{
	char account[33];
	unsigned char key[32];
	enum xk_result state;
	int rc = 4;
	if (getenv("XFILE_UNLOCK_FILE"))
		return rc;
	if (account_name(0, account) && (!state_is_fresh(home) || account_name(1, account)))
		return rc;
	state = xk_read(account, key);
	if (state == XK_OK)
		rc = 0;
	else if (state == XK_ABSENT && state_is_fresh(home) && !xf_random(key, 32)) {
		state = xk_add(account, key);
		if (state == XK_OK || state == XK_DUPLICATE)
			rc = 0; /* xp_wrap re-reads the winner of a concurrent init. */
	}
	xf_wipe(key, sizeof(key));
	return rc;
}

static int secret_with_wrap(const unsigned char wrap[32], unsigned char secret[32])
{
	unsigned char record[60];
	int fd = read_local("identity"), rc = 4;
	if (fd >= 0 && !read_exact(fd, record, sizeof(record)) &&
	    !xf_open(wrap, record, identity_label, sizeof(identity_label) - 1, record + 12, 32, record + 44, secret))
		rc = 0;
	if (fd >= 0)
		close(fd);
	if (rc)
		xf_wipe(secret, 32);
	return rc;
}
int xp_load_secret(unsigned char secret[32])
{
	unsigned char wrap[32];
	int rc = xp_wrap(wrap);
	if (!rc)
		rc = secret_with_wrap(wrap, secret);
	else
		xf_wipe(secret, 32);
	xf_wipe(wrap, sizeof(wrap));
	return rc;
}

/* XFILE_UNLOCK_FILE is accepted in Keychain mode ONLY for this command.
 * When identity/state already exists, authenticate the raw recovery key
 * against the protected identity before enrolling it with macOS. */
int xp_keychain_import(void)
{
	unsigned char raw[32], existing[32], secret[32], wrap[32];
	char home[XV_PATH], account[33];
	enum xk_result state;
	int rc = 4;
	if (wrap_backend() != WRAP_KEYCHAIN || !getenv("XFILE_UNLOCK_FILE") ||
	    init_home() || xp_home(home) || raw_from_file(home, raw) || derive_wrap(raw, wrap))
		goto done;
	if (!state_is_fresh(home) && secret_with_wrap(wrap, secret))
		goto done;
	if (account_name(1, account))
		goto done;
	state = xk_read(account, existing);
	if (state == XK_ABSENT) {
		state = xk_add(account, raw);
		if (state == XK_OK || state == XK_DUPLICATE)
			state = xk_read(account, existing);
	}
	if (state == XK_OK && !memcmp(raw, existing, sizeof(raw)))
		rc = 0;
done:
	xf_wipe(raw, sizeof(raw));
	xf_wipe(existing, sizeof(existing));
	xf_wipe(secret, sizeof(secret));
	xf_wipe(wrap, sizeof(wrap));
	return rc;
}

/* Only a fresh state may create its default key. A caller-specified key is
 * always caller-owned, including when the supplied pathname is missing. */
static int prepare_file(const char *home)
{
	char path[XV_PATH], *leaf;
	unsigned char raw[32];
	int dir, rc = 4;
	if (xp_file_path(path) || !*path || in_tree(path, home))
		return 4;
	if (presence(path) == 1)
		return 0; /* xp_wrap authenticates and checks permissions. */
	if (getenv("XFILE_UNLOCK_FILE") || !state_is_fresh(home))
		return 4;
	leaf = strrchr(path, '/');
	*leaf++ = 0;
	if (!safe_parent(path))
		return 4;
	dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (dir >= 0) {
		if (!xf_random(raw, sizeof(raw))) {
			rc = write_private_at(dir, leaf, raw, sizeof(raw), 0);
			if (rc == 3)
				rc = 0; /* Another device home may share this default key. */
		}
		close(dir);
	}
	xf_wipe(raw, sizeof(raw));
	return rc;
}

/* Retain evidence that an identity existed even if its encrypted record is
 * later lost. The public marker never authenticates or unlocks an identity. */
static int check_device_id(int dir, const unsigned char secret[32])
{
	unsigned char pub[32], saved[32];
	int fd, rc = 4;
	xf_public(pub, secret);
	fd = openat(dir, "device-id", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd >= 0) {
		if (private_fd(fd, 0) && !read_exact(fd, saved, sizeof(saved)) &&
		    !memcmp(pub, saved, sizeof(pub)))
			rc = 0;
		close(fd);
	} else if (errno == ENOENT) {
		rc = write_private_at(dir, "device-id", pub, sizeof(pub), 0);
	}
	return rc;
}

static int new_identity(int dir)
{
	unsigned char secret[32], wrap[32], record[60];
	int rc = 4;
	if (xp_wrap(wrap) || xf_random(secret, sizeof(secret)) ||
	    xf_random(record, 12) ||
	    xf_seal(wrap, record, identity_label, sizeof(identity_label) - 1,
		    secret, sizeof(secret), record + 12, record + 44))
		goto end;
	rc = write_private_at(dir, "identity", record, sizeof(record), 0);
end:
	xf_wipe(wrap, sizeof(wrap));
	xf_wipe(secret, sizeof(secret));
	return rc;
}

int xp_bootstrap(int allow_new)
{
	char home[XV_PATH];
	struct stat sb;
	unsigned char secret[32];
	enum wrap_backend backend;
	int dir, rc = 4;
	if (allow_new) {
		const char *vault = getenv("XFILE_VAULT_DIR");
		if (vault && *vault) {
			char trees[XV_PATH];
			int n = snprintf(trees, sizeof(trees), "%s/trees", vault);
			if (n < 0 || n >= (int)sizeof(trees))
				return 4;
			if (presence(trees) != 0)
				allow_new = 0;
		}
	}
	if (xp_home(home) && (!allow_new || init_home() || xp_home(home)))
		return 4;
	dir = open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (!private_fd(dir, 1))
		goto end;
	/* A descriptor lock on the state directory needs no removable lockfile.
	 * It serializes competing first-use processes and is released on exit. */
	if (lock_directory(dir))
		goto end;
	backend = wrap_backend();
	if (backend == WRAP_INVALID)
		goto end;
	if (fstatat(dir, "identity", &sb, AT_SYMLINK_NOFOLLOW)) {
		if (errno != ENOENT || !allow_new || !state_is_fresh(home))
			goto end;
		rc = backend == WRAP_FILE ? prepare_file(home) : prepare_keychain(home);
		if (rc)
			goto end;
		rc = new_identity(dir);
		if (rc)
			goto end;
	}
	rc = xp_load_secret(secret);
	if (rc) {
		if (backend == WRAP_FILE)
			fputs("xfile: unable to open the device identity using file-based unlock. "
			      "Check the original identity and its 32-byte unlock file (mode 0600).\n", stderr);
		else
			fputs("xfile: unable to open the device identity using the macOS Keychain. "
			      "Check the original identity, keychain-id and matching Keychain item.\n", stderr);
	} else
		rc = check_device_id(dir, secret);
end:
	if (dir >= 0)
		close(dir);
	xf_wipe(secret, sizeof(secret));
	return rc;
}

static int private_trees(int dir)
{
	struct stat sb;
	return !fstatat(dir, "trees", &sb, AT_SYMLINK_NOFOLLOW) && S_ISDIR(sb.st_mode) &&
	       sb.st_uid == geteuid() && !(sb.st_mode & 077);
}

/* A dev.2 local-only vault could have been created without an identity.
 * Its original key still unlocks it; never replace this ambiguous state
 * with a new identity. Only use this compatibility path for an existing
 * worktree. Vault operations authenticate encrypted records as usual. */
int xp_legacy_local(void)
{
	const char *vault = getenv("XFILE_VAULT_DIR");
	char home[XV_PATH];
	DIR *dir;
	struct dirent *entry;
	unsigned char wrap[32];
	int trees = 0, rc = 4;
	if (xp_home(home) || !(dir = opendir(home)))
		return 4;
	if (vault && *vault) {
		int external = open(vault, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
		trees = private_fd(external, 1) && private_trees(external);
		if (external >= 0)
			close(external);
	}
	for (;;) {
		errno = 0;
		entry = readdir(dir);
		if (!entry) {
			if (!errno && trees)
				rc = xp_wrap(wrap);
			break;
		}
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		if (strcmp(entry->d_name, "trees") || !private_trees(dirfd(dir)))
			break;
		trees = 1;
	}
	closedir(dir);
	xf_wipe(wrap, sizeof(wrap));
	return rc;
}

int xp_ident(int init)
{
	unsigned char secret[32], pub[32];
	char hex[65];
	int rc = init ? xp_bootstrap(1) : 0;
	if (!rc)
		rc = xp_load_secret(secret);
	if (!rc) {
		xf_public(pub, secret);
		xp_hex(pub, sizeof(pub), hex);
		puts(hex);
	}
	xf_wipe(secret, sizeof(secret));
	return rc;
}
static int text_copy(char *dest, size_t n, const char *source)
{
	size_t len = strlen(source);
	if (!len || len >= n)
		return -1;
	memcpy(dest, source, len + 1);
	return 0;
}
static int valid_name(const char *s)
{
	if (!*s || strlen(s) >= XP_ALIAS)
		return 0;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '-' && *s != '_' && *s != '.')
			return 0;
	return 1;
}
/* Endpoints are mechanical routes only. Identity always comes from Noise IK. */
int xp_endpoint(const char *value, char *host, size_t hostcap, char port[6])
{
	const char *v, *colon;
	size_t n;
	unsigned long pn = 0;
	if (!strcmp(value, "receive:only"))
		return 4;
	if (!strcmp(value, "lan:auto"))
		return 3;
	if (!strncmp(value, "unix:", 5))
		return value[5] == '/' && strlen(value + 5) < sizeof(((struct sockaddr_un *)0)->sun_path) ? 1 : -1;
	if (!strncmp(value, "tcp:", 4))
		v = value + 4;
	else if (!strncmp(value, "relay:", 6))
		v = value + 6;
	else
		return -1;
	if (*v == '[') {
		v++;
		colon = strchr(v, ']');
		if (!colon || colon[1] != ':')
			return -1;
		n = (size_t)(colon - v);
		colon += 2;
	} else {
		colon = strchr(v, ':');
		if (!colon)
			return -1;
		n = (size_t)(colon - v);
		colon++;
	}
	if (!n || n >= hostcap || !*colon || strlen(colon) > 5)
		return -1;
	for (size_t i = 0; i < n; i++)
		if (!(isalnum((unsigned char)v[i]) || strchr(".:%_-", v[i])))
			return -1;
	for (const char *s = colon; *s; s++) {
		if (*s < '0' || *s > '9')
			return -1;
		pn = pn * 10 + (unsigned)(*s - '0');
	}
	if (!pn || pn > 65535)
		return -1;
	memcpy(host, v, n);
	host[n] = 0;
	memcpy(port, colon, strlen(colon) + 1);
	return value[0] == 'r' ? 2 : 0;
}
static int parse_profile(char *data, struct xp_profile *p)
{
	char *next = data, *line, host[XP_ENDPOINT], port[6], canon[XV_PATH];
	int fields = 0;
	memset(p, 0, sizeof(*p));
	while (next) {
		char *val;
		size_t len;
		line = next;
		next = strchr(line, '\n');
		if (next)
			*next++ = 0;
		len = strlen(line);
		if (len && line[len - 1] == '\r')
			line[--len] = 0;
		if (!*line || line[0] == '#')
			continue;
		if (!len || strpbrk(line, "\t\r"))
			return 2;
		val = strchr(line, ' ');
		if (!val || val == line || !val[1] || val[1] == ' ')
			return 2;
		*val++ = 0;
		if (!strcmp(line, "workspace") && !(fields & 1)) {
			if (xp_decode_hex(val, p->workspace, 16))
				return 2;
			fields |= 1;
		} else if (!strcmp(line, "name") && !(fields & 2)) {
			if (!valid_name(val) || text_copy(p->name, sizeof(p->name), val))
				return 2;
			fields |= 2;
		} else if (!strcmp(line, "root") && !(fields & 4)) {
			if (val[0] != '/' || text_copy(p->root, sizeof(p->root), val) ||
			    !realpath(val, canon) || strcmp(val, canon))
				return 2;
			fields |= 4;
		} else if (!strcmp(line, "listen") && !(fields & 8)) {
			int kind = xp_endpoint(val, host, sizeof(host), port);
			if (kind < 0 || kind > 2 ||
			    text_copy(p->listen, sizeof(p->listen), val))
				return 2;
			fields |= 8;
		} else if (!strcmp(line, "discovery") && !p->discovery[0]) {
			struct in_addr iface;
			if (inet_pton(AF_INET, val, &iface) != 1 || !iface.s_addr ||
			    text_copy(p->discovery, sizeof(p->discovery), val))
				return 2;
		} else if (!strcmp(line, "peer") && p->count < XP_MAX_PEERS) {
			struct xp_node *q = p->nodes + p->count;
			char *key = strchr(val, ' '), *ep;
			if (!key)
				return 2;
			*key++ = 0;
			ep = strchr(key, ' ');
			if (!ep)
				return 2;
			*ep++ = 0;
			if (!valid_name(val) || text_copy(q->alias, sizeof(q->alias), val) ||
			    xp_decode_hex(key, q->pub, 32) || text_copy(q->endpoint, sizeof(q->endpoint), ep) ||
			    xp_endpoint(ep, host, sizeof(host), port) < 0)
				return 2;
			for (size_t i = 0; i < p->count; i++)
				if (!strcmp(p->nodes[i].alias, q->alias) || !memcmp(p->nodes[i].pub, q->pub, 32))
					return 2;
			p->count++;
		} else
			return 2;
	}
	if (fields != 15)
		return 2;
	if (p->discovery[0] && xp_endpoint(p->listen, host, sizeof(host), port) != 0)
		return 2;
	for (size_t i = 0; i < p->count; i++)
		if (!strcmp(p->nodes[i].alias, p->name) ||
		    (!strcmp(p->nodes[i].endpoint, "lan:auto") && !p->discovery[0]))
			return 2;
	return 0;
}
static void profile_name(const char *root, char name[73])
{
	unsigned char digest[32];
	memcpy(name, "profile-", 8);
	xf_sha256(root, strlen(root), digest);
	xp_hex(digest, 32, name + 8);
}
static int profile_location_ok(const char *root)
{
	char home[XV_PATH], key[XV_PATH], canonical[XV_PATH];
	if (xp_home(home) || in_tree(home, root) || in_tree(root, home) ||
	    xp_file_path(key) || (*key && (!realpath(key, canonical) ||
					   strcmp(canonical, key) || in_tree(key, root))))
		return 4;
	return 0;
}

static int read_profile(int fd, struct xp_profile *p, char **original)
{
	struct stat sb;
	char *data, *copy;
	int rc = 4;
	if (fstat(fd, &sb) || sb.st_size < 1 || sb.st_size > CFG_LIMIT)
		return 2;
	data = malloc((size_t)sb.st_size + 1);
	if (!data)
		return 7;
	if (read_exact(fd, (unsigned char *)data, (size_t)sb.st_size) ||
	    memchr(data, 0, (size_t)sb.st_size))
		goto end;
	data[sb.st_size] = 0;
	copy = strdup(data);
	if (!copy) {
		rc = 7;
		goto end;
	}
	rc = parse_profile(copy, p);
	free(copy);
	if (!rc)
		rc = profile_location_ok(p->root);

	if (!rc && original) {
		*original = data;
		data = NULL;
	}
end:
	free(data);
	return rc;
}
int xp_load_profile(struct xp_profile *p)
{
	char cwd[XV_PATH], name[73], *slash;
	int fd, rc;
	if (!getcwd(cwd, sizeof(cwd)))
		return 4;
	for (;;) {
		profile_name(cwd, name);
		fd = read_local(name);
		if (fd >= 0) {
			rc = read_profile(fd, p, NULL);
			close(fd);
			return !rc && !strcmp(cwd, p->root) ? 0 : 4;
		}
		slash = strrchr(cwd, '/');
		if (!slash || slash == cwd)
			break;
		*slash = 0;
	}
	/* Local preview installations may still hold a single active profile.
	 * All callers binding content additionally compare ctx->root exactly. */
	fd = read_local("profile");
	if (fd < 0)
		return 4;
	rc = read_profile(fd, p, NULL);
	close(fd);
	return rc;
}
/* Serialize explicit imports and invitation merges. The directory inode is
 * stable across atomic profile replacement. Readers see whole profiles. */
static int profile_dir(void)
{
	char home[XV_PATH];
	int fd;
	if (xp_home(home))
		return -1;
	fd = open(home, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (private_fd(fd, 1) && !lock_directory(fd))
		return fd;
	if (fd >= 0)
		close(fd);
	return -1;
}

int xp_config(const char *file, int save)
{
	struct xp_profile p;
	char *raw = NULL, name[73];
	int fd = open(file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK), rc = 4;
	if (private_fd(fd, 0))
		rc = read_profile(fd, &p, save ? &raw : NULL);
	if (fd >= 0)
		close(fd);
	if (!rc && save) {
		int dir = profile_dir();
		profile_name(p.root, name);
		rc = dir < 0 ? 4 : write_private_at(dir, name, raw, strlen(raw), 1);
		if (dir >= 0)
			close(dir);
	}
	free(raw);
	return rc;
}

/* Keep absent distinct from malformed/inaccessible. A legacy profile for
 * this root is carried forward only after passing all its original checks. */
static int pair_read(int dir, const char *root, struct xp_profile *out, char **raw)
{
	char name[73];
	int fd, legacy = 0, rc;
	profile_name(root, name);
	fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0 && errno == ENOENT) {
		legacy = 1;
		fd = openat(dir, "profile", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	}
	if (fd < 0)
		return errno == ENOENT ? 5 : 4;
	rc = private_fd(fd, 0) ? read_profile(fd, out, raw) : 4;
	close(fd);
	if (!rc && strcmp(root, out->root)) {
		if (raw) {
			free(*raw);
			*raw = NULL;
		}
		rc = legacy ? 5 : 4;
	}
	return rc;
}

static int pair_public_key(unsigned char pub[32])
{
	unsigned char secret[32];
	int rc = xp_load_secret(secret);
	if (!rc)
		xf_public(pub, secret);
	xf_wipe(secret, sizeof(secret));
	return rc;
}

int xp_device_name(char name[XP_ALIAS])
{
	char host[256] = { 0 }, suffix[13];
	unsigned char pub[32];
	size_t at = 0;
	if (pair_public_key(pub))
		return 4;
	xp_hex(pub, 6, suffix);
	if (gethostname(host, sizeof(host) - 1))
		memcpy(host, "device", 7);
	for (const char *p = host; *p && at < XP_ALIAS - sizeof(suffix) - 1; p++) {
		unsigned char c = (unsigned char)*p;
		name[at++] = (c < 128 && (isalnum(c) || c == '-' || c == '.' || c == '_')) ?
			     (char)c : '-';
	}
	name[at++] = '-';
	memcpy(name + at, suffix, sizeof(suffix));
	return 0;
}

int xp_pair_prepare(const char *root, const char *name, const char *listen,
		    const unsigned char *workspace, struct xp_profile *out)
{
	char canonical[XV_PATH], hostname[XP_ALIAS], host[XP_ENDPOINT], port[6];
	int dir, rc;
	if (!root || strpbrk(root, "\n\r\t") || !realpath(root, canonical) ||
	    strcmp(root, canonical) || !listen)
		return 2;
	if (profile_location_ok(root))
		return 4;
	dir = profile_dir();
	if (dir < 0)
		return 4;
	rc = pair_read(dir, root, out, NULL);
	close(dir);
	if (rc != 5) {
		if (!rc) {
			out->pair_existing = 1;
			if (workspace && memcmp(workspace, out->workspace, 16))
				rc = 3;
		}
		return rc;
	}

	memset(out, 0, sizeof(*out));
	if (!name) {
		if (xp_device_name(hostname))
			return 4;
		name = hostname;
	}
	if (!valid_name(name) || text_copy(out->name, sizeof(out->name), name) ||
	    xp_endpoint(listen, host, sizeof(host), port) != 0 ||
	    text_copy(out->listen, sizeof(out->listen), listen) ||
	    text_copy(out->root, sizeof(out->root), root))
		return 2;
	if (workspace)
		memcpy(out->workspace, workspace, 16);
	else if (xf_random(out->workspace, 16))
		return 7;
	return 0;
}

/* An authenticated peer that used to receive only may now offer a
 * route. Replace just its route, retaining all unrelated profile text. */
static int upgrade_receive_route(int dir, const char *root, char *raw,
				 const char *alias, const char *endpoint, int save)
{
	size_t alias_len = strlen(alias), old_len = strlen("receive:only");
	char name[73], *line = raw;
	while (*line) {
		char *end = strchr(line, '\n'), *route;
		size_t len = end ? (size_t)(end - line) : strlen(line);
		if (len && line[len - 1] == '\r')
			len--;
		/* peer <alias> <64 hex> receive:only */
		if (len == 5 + alias_len + 1 + 64 + 1 + old_len &&
		    !memcmp(line, "peer ", 5) && !memcmp(line + 5, alias, alias_len) &&
		    line[5 + alias_len] == ' ') {
			size_t cap = strlen(raw) - old_len + strlen(endpoint) + 1;
			char *updated;
			int rc = 7;
			route = line + len - old_len;
			if (memcmp(route, "receive:only", old_len) || cap > CFG_LIMIT + 1)
				return 3;
			if (!save)
				return 0;
			updated = malloc(cap);
			if (updated) {
				size_t head = (size_t)(route - raw);
				memcpy(updated, raw, head);
				strcpy(updated + head, endpoint);
				strcpy(updated + head + strlen(endpoint), route + old_len);
				profile_name(root, name);
				rc = write_private_at(dir, name, updated, cap - 1, 1);
				free(updated);
			}
			return rc;
		}
		if (!end)
			break;
		line = end + 1;
	}
	return 3;
}

static int pair_update(const struct xp_profile *base, const char *alias,
		       const unsigned char pub[32], const char *endpoint, int save)
{
	struct xp_profile live;
	char *raw = NULL, *data = NULL;
	char name[73], key[65], workspace[33], host[XP_ENDPOINT], port[6];
	unsigned char local[32];
	size_t rawlen, cap;
	int dir, rc, n, kind;
	if (!valid_name(alias) || !strcmp(alias, base->name) || !endpoint)
		return 2;
	if (pair_public_key(local) || !memcmp(local, pub, 32))
		return 4;
	kind = xp_endpoint(endpoint, host, sizeof(host), port);
	if (kind != 0 && kind != 4)
		return 2;
	dir = profile_dir();
	if (dir < 0)
		return 4;
	rc = pair_read(dir, base->root, &live, &raw);
	if (rc == 5 && !base->pair_existing) {
		live = *base;
		live.count = 0;
		rc = 0;
	}
	if (rc)
		goto out;
	if (strcmp(live.name, base->name) || strcmp(live.listen, base->listen) ||
	    memcmp(live.workspace, base->workspace, 16)) {
		rc = 3;
		goto out;
	}
	for (size_t i = 0; i < live.count; i++) {
		const struct xp_node *peer = &live.nodes[i];
		int same_key = !memcmp(pub, peer->pub, 32);
		int same_alias = !strcmp(alias, peer->alias);
		if (same_key || same_alias) {
			/* A source may already know an inbound route for this
			 * receiver. Do not replace it with receive:only. */
			rc = 3;
			if (same_key && same_alias) {
				if (kind == 4 || !strcmp(endpoint, peer->endpoint))
					rc = 0;
				else if (raw && !strcmp(peer->endpoint, "receive:only"))
					rc = upgrade_receive_route(dir, base->root, raw, alias, endpoint, save);
			}
			goto out;
		}
	}
	if (live.count == XP_MAX_PEERS) {
		rc = 3;
		goto out;
	}
	for (size_t i = 0; i < base->count; i++)
		if (!strcmp(alias, base->nodes[i].alias) || !memcmp(pub, base->nodes[i].pub, 32)) {
			rc = 3; /* Revoked while the invitation was open. */
			goto out;
		}

	/* Append to existing text verbatim, preserving comments, discovery,
	 * routes, and concurrent enrollment of other authorized peers. */
	rawlen = raw ? strlen(raw) : 0;
	cap = rawlen + XV_PATH + 3 * XP_ENDPOINT + 3 * XP_ALIAS + 256;
	data = malloc(cap);
	if (!data) {
		rc = 7;
		goto out;
	}
	xp_hex(pub, 32, key);
	if (raw) {
		n = snprintf(data, cap, "%s%speer %s %s %s\n", raw,
			     raw[rawlen - 1] == '\n' ? "" : "\n", alias, key, endpoint);
	} else {
		xp_hex(base->workspace, 16, workspace);
		n = snprintf(data, cap, "workspace %s\nname %s\nroot %s\nlisten %s\npeer %s %s %s\n",
			     workspace, base->name, base->root, base->listen, alias, key, endpoint);
	}
	if (n < 0 || (size_t)n >= cap || n > CFG_LIMIT) {
		rc = 7;
		goto out;
	}
	profile_name(base->root, name);
	rc = save ? write_private_at(dir, name, data, (size_t)n, 1) : 0;
out:
	free(data);
	free(raw);
	close(dir);
	return rc;
}
int xp_pair_check(const struct xp_profile *base, const char *alias,
		  const unsigned char pub[32], const char *endpoint)
{
	return pair_update(base, alias, pub, endpoint, 0);
}

int xp_pair_merge(const struct xp_profile *base, const char *alias,
		  const unsigned char pub[32], const char *endpoint)
{
	return pair_update(base, alias, pub, endpoint, 1);
}

int xp_peer_key(const char *alias, unsigned char out[32])
{
	struct xp_profile p;
	if (xp_load_profile(&p))
		return 4;
	for (size_t i = 0; i < p.count; i++)
		if (!strcmp(alias, p.nodes[i].alias)) {
			memcpy(out, p.nodes[i].pub, 32);
			return 0;
		}
	return 4;
}
int xp_check_root(const char *root)
{
	struct xp_profile p;
	return root && !xp_load_profile(&p) && !strcmp(root, p.root) ? 0 : 4;
}

int xp_workspace(const char *root, unsigned char out[16])
{
	struct xp_profile p;
	if (!root || xp_load_profile(&p) || strcmp(root, p.root))
		return 4;
	memcpy(out, p.workspace, 16);
	return 0;
}
