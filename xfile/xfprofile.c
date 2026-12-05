#ifndef _POSIX_C_SOURCE
# define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
# define _XOPEN_SOURCE 700
#endif
#include "xfpeer_int.h"
#include "xfkeychain.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <sys/un.h>
#include <arpa/inet.h>
#define CFG_LIMIT (96 * 1024)

static int private_fd(int fd, int directory)
{
	struct stat sb;
	return fd >= 0 && !fstat(fd, &sb) && sb.st_uid == geteuid() &&
	       !(sb.st_mode & 077) && (directory ? S_ISDIR(sb.st_mode) : (S_ISREG(sb.st_mode) && sb.st_nlink == 1));
}
int xp_home(char out[XV_PATH])
{
	const char *p = getenv("XFILE_HOME"), *home = getenv("HOME");
	char resolved[XV_PATH];
	int fd, n;
	if (p)
		n = snprintf(out, XV_PATH, "%s", p);
	else if (home && *home)
		n = snprintf(out, XV_PATH, "%s/.local/state/git-xfile", home);
	else
		return 4;
	if (n < 1 || n >= XV_PATH || out[0] != '/' || !realpath(out, resolved) ||
	    strcmp(out, resolved))
		return 4;
	fd = open(out, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (!private_fd(fd, 1)) {
		if (fd >= 0)
			close(fd);
		return 4;
	}
	close(fd);
	return 0;
}
/* Initialize only explicit user state directories; ordinary list/read never
 * creates a profile, opens a listener or changes another checkout. */
static int init_home(void)
{
	const char *chosen = getenv("XFILE_HOME"), *base = getenv("HOME");
	char path[XV_PATH], parent[XV_PATH], *slash;
	int n;
	if (chosen) {
		if (chosen[0] != '/' || strlen(chosen) >= sizeof(path))
			return 4;
		memcpy(path, chosen, strlen(chosen) + 1);
	} else {
		if (!base || base[0] != '/')
			return 4;
		n = snprintf(path, sizeof(path), "%s/.local/state/git-xfile", base);
		if (n < 0 || n >= (int)sizeof(path))
			return 4;
		for (slash = path + strlen(base) + 1; (slash = strchr(slash, '/')) != NULL; slash++) {
			struct stat sb;
			*slash = 0;
			if ((mkdir(path, 0700) && errno != EEXIST) || lstat(path, &sb) ||
			    !S_ISDIR(sb.st_mode) || sb.st_uid != geteuid() || (sb.st_mode & 022))
				return 4;
			*slash = '/';
		}
	}
	memcpy(parent, path, strlen(path) + 1);
	slash = strrchr(parent, '/');
	if (!slash || slash == parent || !slash[1])
		return 4;
	*slash = 0;
	if (!realpath(parent, (char[XV_PATH]){ 0 }))
		return 4;
	if (mkdir(path, 0700) && errno != EEXIST)
		return 4;
	return xp_home(path);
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
	if (!value || !strcmp(value, "file"))
		return WRAP_FILE;
	if (!strcmp(value, "keychain") && xk_supported())
		return WRAP_KEYCHAIN;
	return WRAP_INVALID;
}

/* Read only an exact-length file held privately by this account. */
static int raw_from_file(const char *home, unsigned char key[32])
{
	const char *path = getenv("XFILE_UNLOCK_FILE");
	char canonical[XV_PATH];
	int fd, rc = 4;
	if (!path || path[0] != '/' || !realpath(path, canonical) ||
	    strcmp(canonical, path) || in_tree(canonical, home))
		return rc;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (private_fd(fd, 0))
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
/* Directory is private, and installation is atomic. Initialization never
 * replaces an existing identity, including after concurrent initialization. */
static int write_private(const char *name, const void *buf, size_t n, int replace)
{
	char home[XV_PATH], tmp[] = ".xfile-XXXXXXXXXXXXXXXX", hex[17];
	unsigned char rnd[8];
	int dir, fd, rc = 7;
	if (xp_home(home) || xf_random(rnd, sizeof(rnd)))
		return 4;
	xp_hex(rnd, sizeof(rnd), hex);
	memcpy(tmp + 7, hex, 16);
	dir = open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (!private_fd(dir, 1)) {
		if (dir >= 0)
			close(dir);
		return 4;
	}
	fd = openat(dir, tmp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd >= 0) {
		int ok = !write_all(fd, buf, n) && !fsync(fd);
		if (close(fd))
			ok = 0;
		if (ok) {
			int r = replace ? renameat(dir, tmp, dir, name) : linkat(dir, tmp, dir, name, 0);
			if (!r)
				rc = 0;
			else if (!replace && errno == EEXIST)
				rc = 3;
		}
		unlinkat(dir, tmp, 0);
		if (!rc && fsync(dir))
			rc = 7;
	}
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
		    strcmp(entry->d_name, "keychain-id")) {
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

/* Only explicit identity initialization creates a new wrapping key. An
 * existing or inaccessible item is never overwritten by XFile. */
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

int xp_ident(int init)
{
	unsigned char secret[32], wrap[32], record[60], pub[32];
	char hex[65];
	int rc = 4;
	if (init) {
		enum wrap_backend backend = wrap_backend();
		char home[XV_PATH];
		if (backend == WRAP_INVALID || init_home() || xp_home(home) ||
		    (backend == WRAP_KEYCHAIN && prepare_keychain(home)) || xp_wrap(wrap) || xf_random(secret, 32) || xf_random(record, 12) ||
		    xf_seal(wrap, record, identity_label, sizeof(identity_label) - 1, secret, 32, record + 12, record + 44))
			goto end;
		rc = write_private("identity", record, sizeof(record), 0);
		if (rc && rc != 3)
			goto end;
	}
	rc = xp_load_secret(secret);
	if (!rc) {
		xf_public(pub, secret);
		xp_hex(pub, 32, hex);
		puts(hex);
	}
end:
	xf_wipe(secret, 32);
	xf_wipe(wrap, 32);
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
			if (xp_endpoint(val, host, sizeof(host), port) < 0 || !strcmp(val, "lan:auto") ||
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
static int read_profile(int fd, struct xp_profile *p, int save)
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
	if (!rc) {
		char home[XV_PATH], uk[XV_PATH];
		const char *k = getenv("XFILE_UNLOCK_FILE");
		if (xp_home(home) || in_tree(home, p->root) ||
		    (k && (!realpath(k, uk) || in_tree(uk, p->root))))
			rc = 4;
	}
	if (!rc && save) {
		char name[73];
		profile_name(p->root, name);
		rc = write_private(name, data, (size_t)sb.st_size, 1);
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
			rc = read_profile(fd, p, 0);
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
	rc = read_profile(fd, p, 0);
	close(fd);
	return rc;
}
int xp_config(const char *file, int save)
{
	struct xp_profile p;
	int fd = open(file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK), rc = 4;
	if (private_fd(fd, 0))
		rc = read_profile(fd, &p, save);
	if (fd >= 0)
		close(fd);
	return rc;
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
