/* SPDX-License-Identifier: GPL-2.0-only */
/* Per-worktree encrypted item store. All record and object names are random
 * identifiers. Private metadata is authenticated under the caller's wrap key. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
# define _DARWIN_C_SOURCE 1
#endif
#ifndef _GNU_SOURCE
# define _GNU_SOURCE
#endif
#include "xfvault.h"
#include "xfcrypto.h"
#include "xfunicode.h"
#include "xfaudit.h"
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#ifdef __linux__
# include <sys/syscall.h>
#endif
#ifdef __APPLE__
# include <sys/attr.h>
#endif

#define XV_CHUNK	(4U * 1024U * 1024U)
#define XV_MAX_FILE	((uint64_t)64 << 30)
#define XV_MAX_TREE	((uint64_t)100 << 30)
#define XV_MAX_ITEMS	100000U
#define XV_MAX_MANIFEST (16U << 20)
#define XV_META		(XV_PATH + XV_ACL * 64 + 256)
#define DIRFLAGS	(O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#define FILEFLAGS	(O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
struct record {
	struct xv_item item;
	unsigned char owner[32], key[32], digest[32], applied[32], acl[XV_ACL][32], via[XV_ACL][32];
	unsigned n, nvia, has_applied, link_default;
};
struct locked {
	int dir, lock;
	const struct xv_ctx *ctx;
};
static int write_all(int fd, const void *data, size_t n)
{
	const unsigned char *p = data;
	while (n) {
		ssize_t r = write(fd, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		p += r;
		n -= (size_t)r;
	}
	return 0;
}
static int read_all(int fd, void *data, size_t n)
{
	unsigned char *p = data;
	while (n) {
		ssize_t r = read(fd, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		p += r;
		n -= (size_t)r;
	}
	return 0;
}
static int eof(int fd)
{
	char b;
	ssize_t r;
	do {
		r = read(fd, &b, 1);
	} while (r < 0 && errno == EINTR);
	return r == 0;
}
static void put64(unsigned char *p, uint64_t v)
{
	int i;
	for (i = 7; i >= 0; i--) {
		p[i] = (unsigned char)v;
		v >>= 8;
	}
}
static uint64_t get64(const unsigned char *p)
{
	uint64_t v = 0;
	int i;
	for (i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}
static void put32(unsigned char *p, uint32_t v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}
static uint32_t get32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void objname(char name[36], char type, const unsigned char id[16])
{
	static const char hex[] = "0123456789abcdef";
	int i;
	name[0] = type;
	name[1] = '-';
	for (i = 0; i < 16; i++) {
		name[2 + 2 * i] = hex[id[i] >> 4];
		name[3 + 2 * i] = hex[id[i] & 15];
	}
	name[34] = 0;
}
static int newname(char name[36], char type)
{
	unsigned char id[16];
	if (xf_random(id, sizeof(id)))
		return -1;
	objname(name, type, id);
	return 0;
}
static int legacy_component_ok(const unsigned char *s, size_t n)
{
	size_t i;
	if (!n || n > 255 || s[n - 1] == '.' || s[n - 1] == ' ' ||
	    (n >= 4 && !strncasecmp((const char *)s, ".git", 4) && (n == 4 || s[4] == '~')) ||
	    (n >= 5 && !strncasecmp((const char *)s, "git~", 4)))
		return 0;
	for (i = 0; i < n; i++) {
		unsigned c = s[i];
		if (c < 128) {
			if (c < 32 || c == 127 || strchr("\\:*?\"<>|", c))
				return 0;
		} else {
			/* Conservative portable set: ASCII plus unified CJK ideographs.
			 * Other Unicode needs normalization and portable case folding. */
			unsigned cp;
			if (c < 0xe0 || c > 0xef || i + 2 >= n ||
			    (s[i + 1] & 0xc0) != 0x80 || (s[i + 2] & 0xc0) != 0x80)
				return 0;
			cp = ((c & 15) << 12) | ((s[i + 1] & 63) << 6) | (s[i + 2] & 63);
			if (cp < 0x4e00 || cp > 0x9fff)
				return 0;
			i += 2;
		}
	}
	{
		size_t stem = 0;
		while (stem < n && s[stem] != '.')
			stem++;
		if ((stem == 3 && (!strncasecmp((const char *)s, "con", 3) ||
				   !strncasecmp((const char *)s, "prn", 3) || !strncasecmp((const char *)s, "nul", 3) ||
				   !strncasecmp((const char *)s, "aux", 3))) ||
		    (stem == 4 && (!strncasecmp((const char *)s, "com", 3) || !strncasecmp((const char *)s, "lpt", 3)) &&
		     s[3] >= '0' && s[3] <= '9'))
			return 0;
	}
	return 1;
}
static int path_ok(const char *path, int legacy)
{
	const char *s = path, *end;
	unsigned depth = 0;
	if (!s || !*s || strlen(s) >= XV_PATH)
		return 0;
	for (;;) {
		if (++depth > 128)
			return 0;
		end = strchr(s, '/');
		if (!xfu_valid_component(s, end ? (size_t)(end - s) : strlen(s)) &&
		    !(legacy && legacy_component_ok((const unsigned char *)s, end ? (size_t)(end - s) : strlen(s))))
			return 0;
		if (!end)
			return 1;
		s = end + 1;
	}
}
int xv_path_ok(const char *path)
{
	return path_ok(path, 0);
}
int xv_stored_path_ok(const char *path)
{
	return path_ok(path, 1);
}

/* Authenticated old records remain listable and removable even if their names
 * are now excluded by stronger device-name rules. New capture/application
 * always validates the current rules. */
static int no_sibling_alias(int dir, const char *component)
{
	DIR *d;
	struct dirent *e;
	int fd = openat(dir, ".", DIRFLAGS), rc = 0;
	unsigned matches = 0;
	if (fd < 0)
		return -1;
	d = fdopendir(fd);
	if (!d) {
		close(fd);
		return -1;
	}
	for (;;) {
		struct stat requested, actual;
		errno = 0;
		e = readdir(d);
		if (!e) {
			if (errno)
				rc = -1;
			break;
		}
		if (!xfu_disk_alias(e->d_name, component))
			continue;
		if (++matches != 1) {
			rc = -1;
			break;
		}
		if (!strcmp(e->d_name, component))
			continue;
		/* A normalizing filesystem may return an equivalent spelling
		 * even for a just-created name. Accept only one matching inode
		 * which the filesystem itself resolves using the requested name. */
		if (fstatat(dir, component, &requested, AT_SYMLINK_NOFOLLOW) ||
		    fstatat(dir, e->d_name, &actual, AT_SYMLINK_NOFOLLOW) ||
		    requested.st_dev != actual.st_dev || requested.st_ino != actual.st_ino) {
			rc = -1;
			break;
		}
	}
	closedir(d);
	if (rc)
		errno = EEXIST;
	return rc;
}

/* Open a path's parent one component at a time. Never follow a symlink. */
static int parent_at(int root, const char *path, int create, char leaf[256])
{
	char tmp[XV_PATH], *p, *slash;
	int cur = openat(root, ".", DIRFLAGS);
	if (!xv_path_ok(path) || cur < 0) {
		if (cur >= 0)
			close(cur);
		errno = EINVAL;
		return -1;
	}
	memcpy(tmp, path, strlen(path) + 1);
	p = tmp;
	while ((slash = strchr(p, '/')) != NULL) {
		int next;
		*slash = 0;
		if (create && no_sibling_alias(cur, p)) {
			close(cur);
			errno = EEXIST;
			return -1;
		}
		next = openat(cur, p, DIRFLAGS);
		if (next < 0 && create && errno == ENOENT &&
		    (!mkdirat(cur, p, 0700) || errno == EEXIST))
			next = openat(cur, p, DIRFLAGS);
		close(cur);
		if (next < 0)
			return -1;
		cur = next;
		p = slash + 1;
	}
	if (create && no_sibling_alias(cur, p)) {
		close(cur);
		errno = EEXIST;
		return -1;
	}
	memcpy(leaf, p, strlen(p) + 1);
	return cur;
}
#define PAIR_INTENT "pair-grants"
#define PAIR_HEADER 36U /* magic and recipient public key */
#define PAIR_ENTRY 40U  /* share ID, version ID and expected policy epoch */
static int recover_pair(struct locked *l);
static int recover_pending(struct locked *l);
static int audit_replay(struct locked *l);
static int enter(struct locked *l, const struct xv_ctx *c, int write_lock)
{
	struct stat st;
	l->ctx = c;
	l->lock = -1;
	l->dir = open(c->store, DIRFLAGS);
	if (l->dir < 0)
		return 7;
	if (fstat(l->dir, &st) || st.st_uid != geteuid() || (st.st_mode & 077))
		goto fail;
	l->lock = openat(l->dir, "lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (l->lock < 0 || fstat(l->lock, &st) || !S_ISREG(st.st_mode) ||
	    st.st_uid != geteuid() || (st.st_mode & 077))
		goto fail;
	if (flock(l->lock, write_lock ? LOCK_EX : LOCK_SH))
		goto fail;
	/* After a crash a reader can be the first to reopen the vault. Do
	 * not serve a partially applied batch. flock upgrade can race, so
	 * recovery re-reads the journal once the exclusive lock is held. */
	if (!write_lock) {
		if (!fstatat(l->dir, PAIR_INTENT, &st, AT_SYMLINK_NOFOLLOW)) {
			if (flock(l->lock, LOCK_EX))
				goto fail;
			write_lock = 1;
		} else if (errno != ENOENT)
			goto fail;
	}
	if (write_lock) {
		int rc = audit_replay(l);
		if (!rc)
			rc = recover_pending(l);
		if (!rc)
			rc = recover_pair(l);
		if (rc) {
			close(l->lock);
			close(l->dir);
			return rc;
		}
	}
	return 0;
fail:
	if (l->lock >= 0)
		close(l->lock);
	close(l->dir);
	return 7;
}
static void leave(struct locked *l)
{
	close(l->lock);
	close(l->dir);
}
/* Withdrawal invalidates work already in flight. The existing lock inode is
 * stable across processes. Empty legacy locks have all-zero generation. */
static int transfer_generation(struct locked *l, unsigned char out[16], int renew)
{
	ssize_t n;
	if (lseek(l->lock, 0, SEEK_SET) < 0)
		return 7;
	if (renew)
		return xf_random(out, 16) || write_all(l->lock, out, 16) || fsync(l->lock) ? 7 : 0;
	do {
		n = read(l->lock, out, 16);
	} while (n < 0 && errno == EINTR);
	if (!n)
		memset(out, 0, 16);
	return n == 0 || n == 16 ? 0 : 7;
}

int xv_begin_transfer(struct xv_ctx *ctx, struct xv_transfer *transfer)
{
	struct locked l;
	int rc = enter(&l, ctx, 0);
	if (!rc) {
		rc = transfer_generation(&l, transfer->generation, 0);
		leave(&l);
	}
	if (!rc)
		ctx->transfer = transfer;
	return rc;
}

/* Atomic exchange requires matching volumes. Check the closest existing
 * parent, including mounts below the checkout, before requesting the body. */
int xv_can_apply(const struct xv_ctx *c, const char *path)
{
	struct stat store, dest;
	char buf[XV_PATH], *p, *next;
	int fd, rc = 0;
	if (!xv_path_ok(path) || stat(c->store, &store))
		return 7;
	fd = open(c->root, DIRFLAGS);
	if (fd < 0)
		return 7;
	memcpy(buf, path, strlen(path) + 1);
	for (p = buf; (next = strchr(p, '/')); p = next + 1) {
		int child;
		*next = 0;
		child = openat(fd, p, DIRFLAGS);
		if (child < 0) {
			if (errno != ENOENT)
				rc = 3;
			break;
		}
		close(fd);
		fd = child;
	}
	if (!rc && fstat(fd, &dest))
		rc = 7;
	if (!rc && dest.st_dev != store.st_dev) {
		fputs("xfile: set XFILE_VAULT_DIR to an owner-only directory outside the checkout on the target filesystem for atomic materialization, or use --sealed-only\n", stderr);
		rc = 7;
	}
	close(fd);
	return rc;
}

static int timed_out(uint64_t expires)
{
	time_t now = time(NULL);
	return now < 0 || (expires && (uint64_t)now >= expires);
}
static size_t encode_record(const struct record *r, unsigned char *p)
{
	unsigned char *s = p;
	size_t len = strlen(r->item.path);
	/* Only a newly opted-in local directory uses XVM3. XVM1/XVM2
	 * cannot distinguish an ordinary registration from --local-only. */
	memcpy(p, r->link_default ? "XVM3" : "XVM2", 4);
	p += 4;
	memcpy(p, r->item.share, 16);
	p += 16;
	memcpy(p, r->item.version, 16);
	p += 16;
	put64(p, r->item.epoch);
	p += 8;
	put64(p, r->item.expires);
	p += 8;
	put64(p, r->item.bytes);
	p += 8;
	*p++ = r->item.kind;
	*p++ = r->item.received;
	*p++ = r->has_applied;
	*p++ = r->n;
	memcpy(p, r->owner, 32);
	p += 32;
	memcpy(p, r->key, 32);
	p += 32;
	memcpy(p, r->digest, 32);
	p += 32;
	memcpy(p, r->applied, 32);
	p += 32;
	memcpy(p, r->acl, r->n * 32);
	p += r->n * 32;
	*p++ = r->nvia;
	memcpy(p, r->via, r->nvia * 32);
	p += r->nvia * 32;
	memcpy(p, r->item.path, len + 1);
	p += len + 1;
	return (size_t)(p - s);
}
static int decode_record(struct record *r, const unsigned char *p, size_t n)
{
	const unsigned char *end = p + n;
	int has_delegates;
	memset(r, 0, sizeof(*r));
	if (n < 193 || (memcmp(p, "XVM1", 4) && memcmp(p, "XVM2", 4) && memcmp(p, "XVM3", 4)))
		return 6;
	r->link_default = p[3] == '3';
	has_delegates = p[3] != '1';
	p += 4;
	memcpy(r->item.share, p, 16);
	p += 16;
	memcpy(r->item.version, p, 16);
	p += 16;
	r->item.epoch = get64(p);
	p += 8;
	r->item.expires = get64(p);
	p += 8;
	r->item.bytes = get64(p);
	p += 8;
	r->item.kind = *p++;
	r->item.received = *p++;
	r->has_applied = *p++;
	r->n = *p++;
	if (r->n > XV_ACL || (r->item.kind != 'f' && r->item.kind != 'd') ||
	    r->has_applied > 1 || r->item.received > 1 || (size_t)(end - p) < 129 + r->n * 32)
		return 6;
	memcpy(r->owner, p, 32);
	memcpy(r->item.owner, p, 32);
	p += 32;
	memcpy(r->key, p, 32);
	p += 32;
	memcpy(r->digest, p, 32);
	memcpy(r->item.digest, p, 32);
	p += 32;
	memcpy(r->applied, p, 32);
	p += 32;
	r->item.materialized = r->has_applied && !memcmp(r->applied, r->digest, 32);
	memcpy(r->acl, p, r->n * 32);
	p += r->n * 32;
	if (has_delegates) {
		r->nvia = *p++;
		if (r->nvia > XV_ACL || (size_t)(end - p) < 1 + r->nvia * 32)
			return 6;
		memcpy(r->via, p, r->nvia * 32);
		p += r->nvia * 32;
	}
	if (r->link_default && (r->item.received || r->item.kind != 'd' || r->n || r->nvia))
		return 6;
	if ((size_t)(end - p) > XV_PATH || end[-1] || memchr(p, 0, (size_t)(end - p - 1)) ||
	    !xv_stored_path_ok((const char *)p))
		return 6;
	memcpy(r->item.path, p, (size_t)(end - p));
	return 0;
}
static int meta_key(const struct locked *l, const unsigned char salt[32], unsigned char out[32])
{
	const char label[] = "Git XFile private item metadata v1";
	return xf_hkdf(salt, 32, l->ctx->wrap, 32, label, sizeof(label) - 1, out, 32);
}
static int put_named(struct locked *l, const struct record *r, char type)
{
	char tmp[36], name[36];
	unsigned char buf[XV_META], salt[32], key[32], tag[16], nonce[12] = { 0 };
	size_t n = encode_record(r, buf);
	int fd = -1, rc = 7;
	objname(name, type, r->item.share);
	if (newname(tmp, 't') || xf_random(salt, 32) || meta_key(l, salt, key) ||
	    xf_seal(key, nonce, name, 34, buf, n, buf, tag))
		goto out;
	fd = openat(l->dir, tmp, O_EXCL | O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		goto out;
	if (!write_all(fd, salt, 32) && !write_all(fd, buf, n) && !write_all(fd, tag, 16) &&
	    !fsync(fd) && !renameat(l->dir, tmp, l->dir, name))
		rc = fsync(l->dir) ? 7 : 0;
	close(fd);
	unlinkat(l->dir, tmp, 0);
out:
	xf_wipe(key, sizeof(key));
	xf_wipe(buf, sizeof(buf));
	return rc;
}
static int get_record(struct locked *l, const char *name, struct record *r)
{
	unsigned char buf[XV_META], salt[32], key[32], tag[16], nonce[12] = { 0 };
	struct stat st;
	int fd = openat(l->dir, name, FILEFLAGS), rc = 6;
	if (fd < 0)
		return errno == ENOENT ? 5 : 7;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 48 || st.st_size > (off_t)(sizeof(buf) + 48))
		goto out;
	{
		size_t n = (size_t)st.st_size - 48;
		if (read_all(fd, salt, 32) || read_all(fd, buf, n) || read_all(fd, tag, 16) ||
		    !eof(fd) || meta_key(l, salt, key) || xf_open(key, nonce, name, 34, buf, n, tag, buf))
			goto out;
		rc = decode_record(r, buf, n);
		if (!rc) {
			char actual[36];
			objname(actual, *name, r->item.share);
			if (strcmp(actual, name))
				rc = 6;
		}
	}
out:
	close(fd);
	xf_wipe(key, sizeof(key));
	xf_wipe(buf, sizeof(buf));
	return rc;
}
static void record_digest(const struct record *r, unsigned char out[32])
{
	unsigned char buf[XV_META];
	size_t len = encode_record(r, buf);
	xf_sha256(buf, len, out);
	xf_wipe(buf, len);
}
static int audit_probe(void *arg, unsigned char mode, const struct xv_event *event,
		       unsigned char digest[32], int *present)
{
	struct locked *l = arg;
	char name[36];
	if (mode == 'G') {
		struct stat st;
		objname(name, 'v', event->version);
		*present = !fstatat(l->dir, name, &st, AT_SYMLINK_NOFOLLOW);
		return *present || errno == ENOENT ? 0 : 7;
	} else {
		struct record r;
		int rc;
		objname(name, 'm', event->share);
		rc = get_record(l, name, &r);
		*present = !rc;
		if (!rc)
			record_digest(&r, digest);
		xf_wipe(&r, sizeof(r));
		return rc == 5 ? 0 : rc;
	}
}
static int audit_replay(struct locked *l)
{
	return xfa_recover(l->dir, l->ctx->wrap, audit_probe, l);
}
static int audit_begin(struct locked *l, const struct record *r, const char *operation,
		       unsigned char mode, unsigned changes, const unsigned char desired[32])
{
	struct xv_event e;
	int rc;
	memset(&e, 0, sizeof(e));
	memcpy(e.operation, operation, strlen(operation) + 1);
	memcpy(e.path, r->item.path, strlen(r->item.path) + 1);
	memcpy(e.share, r->item.share, 16);
	memcpy(e.version, r->item.version, 16);
	e.epoch = r->item.epoch;
	e.changes = changes;
	e.recipients = r->n;
	e.delegates = r->nvia;
	memcpy(e.acl, r->acl, r->n * 32);
	memcpy(e.via, r->via, r->nvia * 32);
	rc = xfa_prepare(l->dir, l->ctx->wrap, mode, desired, &e);
	xf_wipe(&e, sizeof(e));
	return rc;
}
static int put_record(struct locked *l, const struct record *r)
{
	struct record old;
	char name[36];
	unsigned char desired[32], before[32];
	unsigned changes = 0;
	int rc, exists;
	const char *operation;
	objname(name, 'm', r->item.share);
	rc = get_record(l, name, &old);
	exists = !rc;
	if (rc && rc != 5)
		goto out;
	record_digest(r, desired);
	if (exists) {
		record_digest(&old, before);
		if (!memcmp(desired, before, 32)) {
			rc = 0;
			goto out;
		}
	}
	if (!exists || memcmp(old.item.version, r->item.version, 16))
		changes |= XV_AUDIT_CONTENT;
	if ((!exists && (r->n || r->link_default)) ||
	    (exists && (old.link_default != r->link_default || old.n != r->n || memcmp(old.acl, r->acl, r->n * 32))))
		changes |= XV_AUDIT_ACL;
	if ((!exists && r->nvia) || (exists && (old.nvia != r->nvia || memcmp(old.via, r->via, r->nvia * 32))))
		changes |= XV_AUDIT_DELEGATES;
	if ((!exists && r->item.expires) || (exists && old.item.expires != r->item.expires))
		changes |= XV_AUDIT_TTL;
	if (r->has_applied && (!exists || !old.has_applied || memcmp(old.applied, r->applied, 32)))
		changes |= XV_AUDIT_APPLIED;
	if (r->item.received)
		operation = changes & XV_AUDIT_APPLIED ? "materialize" : "receive-sealed";
	else if (!exists)
		operation = "publish";
	else
		operation = changes & XV_AUDIT_CONTENT ? "publish-version" : "change-policy";
	rc = audit_begin(l, r, operation, 'M', changes, desired);
	if (!rc) {
		int mutated = put_named(l, r, 'm');
		rc = audit_replay(l);
		if (!rc)
			rc = mutated;
	}
out:
	xf_wipe(&old, sizeof(old));
	xf_wipe(before, sizeof(before));
	xf_wipe(desired, sizeof(desired));
	return rc;
}
int xv_audit(const struct xv_ctx *c, xv_event_cb fn, void *arg)
{
	struct locked l;
	int rc = enter(&l, c, 1);
	if (!rc) {
		rc = xfa_read(l.dir, c->wrap, fn, arg);
		leave(&l);
	}
	return rc;
}

static int valid_name(const char *s, char type)
{
	return strlen(s) == 34 && s[0] == type && s[1] == '-' && strspn(s + 2, "0123456789abcdef") == 32;
}
typedef int (*walk_record)(struct locked *, const char *, struct record *, void *);
static int records(struct locked *l, walk_record fn, void *arg)
{
	int fd = openat(l->dir, ".", DIRFLAGS), rc = 0;
	DIR *dir;
	struct dirent *e;
	if (fd < 0)
		return 7;
	dir = fdopendir(fd);
	if (!dir) {
		close(fd);
		return 7;
	}
	for (;;) {
		struct record r;
		errno = 0;
		e = readdir(dir);
		if (!e) {
			if (errno)
				rc = 7;
			break;
		}
		if (!valid_name(e->d_name, 'm'))
			continue;
		rc = get_record(l, e->d_name, &r);
		if (!rc)
			rc = fn(l, e->d_name, &r, arg);
		xf_wipe(&r, sizeof(r));
		if (rc)
			break;
	}
	closedir(dir);
	return rc;
}
static int visible(const struct xv_ctx *ctx, const struct record *r, const unsigned char *peer)
{
	unsigned i;
	if (!peer)
		return 1;
	if (r->item.received || timed_out(r->item.expires))
		return 0;
	if (ctx->link) {
		const struct xv_link_grant *link = ctx->link;
		if (memcmp(peer, link->peer, 32))
			return 0;
		if (r->item.kind == 'f' && (link->count != 1 || !link->file_recipient ||
					    memcmp(peer, link->file_recipient, 32)))
			return 0;
		/* An explicit group publication names an immutable record. A new
		 * version, an ACL change, expiry or withdrawal invalidates it. */
		for (size_t j = 0; j < link->count; j++) {
			const struct xv_item *offer = &link->offers[j];
			if (offer->kind == r->item.kind && offer->epoch == r->item.epoch &&
			    !memcmp(offer->share, r->item.share, 16) &&
			    !memcmp(offer->version, r->item.version, 16))
				return 1;
		}
		if (link->count)
			return 0;
	}
	for (i = 0; i < r->n; i++)
		if (!memcmp(r->acl[i], peer, 32))
			return 1;
	return 0;
}
struct list_arg {
	const unsigned char *peer;
	xv_cb cb;
	void *data;
	int default_only;
};
static int list_record(struct locked *l, const char *name, struct record *r, void *arg)
{
	struct list_arg *a = arg;
	(void)l;
	(void)name;
	if ((a->default_only && !r->link_default) || !visible(l->ctx, r, a->peer))
		return 0;
	return a->cb(&r->item, a->data);
}
static int list_items(const struct xv_ctx *c, const unsigned char *peer, xv_cb fn, void *arg,
		      int default_only)
{
	struct locked l;
	struct list_arg a = { peer, fn, arg, default_only };
	int rc = enter(&l, c, 0);
	if (rc)
		return rc;
	rc = records(&l, list_record, &a);
	leave(&l);
	return rc;
}
int xv_list(const struct xv_ctx *c, const unsigned char *peer, xv_cb fn, void *arg)
{
	return list_items(c, peer, fn, arg, 0);
}

int xv_list_linkable(const struct xv_ctx *c, xv_cb fn, void *arg)
{
	return list_items(c, NULL, fn, arg, 1);
}
/* A catalog is encrypted under one key. Verify its selected records by
 * authenticated share ID before a new reader receives that key. No scan of
 * the worktree, payloads, or unrelated registrations is necessary. */
int xv_check_publication(const struct xv_ctx *c, const struct xv_item *items, size_t nr)
{
	struct locked l;
	struct record r;
	uint64_t earliest = 0;
	size_t i;
	int rc;

	if (!items || !nr || nr > XV_PAIR_MAX)
		return 3;
	rc = enter(&l, c, 0);
	if (rc)
		return rc;
	for (i = 0; i < nr; i++) {
		const struct xv_item *expected = &items[i];
		char name[36];
		objname(name, 'm', expected->share);
		rc = get_record(&l, name, &r);
		if (rc == 5) /* withdrawn */
			rc = 3;
		if (rc)
			break;
		if (r.item.received || r.item.kind != expected->kind ||
		    r.item.epoch != expected->epoch ||
		    memcmp(r.item.version, expected->version, sizeof(expected->version)) ||
		    memcmp(r.item.digest, expected->digest, sizeof(expected->digest)) ||
		    strcmp(r.item.path, expected->path)) {
			rc = 3;
			break;
		}
		if (r.item.expires && (!earliest || r.item.expires < earliest))
			earliest = r.item.expires;
	}
	if (!rc && timed_out(earliest))
		rc = 3;
	xf_wipe(&r, sizeof(r));
	leave(&l);
	return rc;
}
struct lookup {
	const char *path;
	struct record *out;
	int found, overlap;
};
static int lookup_record(struct locked *l, const char *name, struct record *r, void *arg)
{
	struct lookup *a = arg;
	(void)l;
	(void)name;
	if (!strcmp(a->path, r->item.path)) {
		if (a->found)
			return 6;
		*a->out = *r;
		a->found = 1;
	} else if (xfu_overlap(a->path, r->item.path))
		a->overlap = 1;
	return 0;
}
static int lookup(struct locked *l, const char *path, struct record *r, int *found)
{
	struct lookup a = { path, r, 0, 0 };
	int rc = records(l, lookup_record, &a);
	*found = a.found;
	return rc ? rc : (a.overlap ? 3 : 0);
}
/* Object stream. AAD binds role, length, sequence number and both identifiers.
 * Entries and body chunks use separate domain-derived keys. */
struct manifest {
	unsigned char *p;
	size_t n, cap, entries, blocks;
	char path[XV_PATH];
	int executable, pending;
	uint64_t size;
	struct xf_sha256_ctx file_hash;
};
static int append_json(struct manifest *j, const void *buf, size_t n)
{
	if (n > XV_MAX_MANIFEST - j->n)
		return 2;
	if (j->n + n > j->cap) {
		unsigned char *p;
		size_t cap = j->cap ? j->cap * 2 : 512;
		while (cap < j->n + n)
			cap *= 2;
		p = realloc(j->p, cap);
		if (!p)
			return 7;
		j->p = p;
		j->cap = cap;
	}
	memcpy(j->p + j->n, buf, n);
	j->n += n;
	return 0;
}
static int json_text(struct manifest *j, const char *s)
{
	return append_json(j, s, strlen(s));
}
static int json_hex(struct manifest *j, const unsigned char digest[32])
{
	static const char hex[] = "0123456789abcdef";
	unsigned char s[64];
	unsigned i;
	for (i = 0; i < 32; i++) {
		s[2 * i] = hex[digest[i] >> 4];
		s[2 * i + 1] = hex[digest[i] & 15];
	}
	return append_json(j, s, sizeof(s));
}
static int json_num(struct manifest *j, uint64_t num)
{
	char buf[32];
	int n = snprintf(buf, sizeof(buf), "%llu", (unsigned long long)num);
	return n < 0 || (size_t)n >= sizeof(buf) ? 7 : append_json(j, buf, (size_t)n);
}
/* Paths have already passed xv_path_ok: no quote, backslash or control code.
 * Therefore all path bytes are emitted verbatim as UTF-8 JSON strings. */
static int json_file_end(struct manifest *j)
{
	unsigned char digest[32];
	int rc;
	if (!j->pending)
		return 0;
	j->pending = 0;
	xf_sha256_final(&j->file_hash, digest);
	rc = json_text(j, j->executable ? "],\"executable\":true,\"path\":\"" : "],\"executable\":false,\"path\":\"");
	if (!rc)
		rc = json_text(j, j->path);
	if (!rc)
		rc = json_text(j, "\",\"sha256\":\"");
	if (!rc)
		rc = json_hex(j, digest);
	if (!rc)
		rc = json_text(j, "\",\"size\":");
	if (!rc)
		rc = json_num(j, j->size);
	if (!rc)
		rc = json_text(j, ",\"type\":\"file\"}");
	return rc;
}
static int json_entry(struct manifest *j, const char *path, char kind, int executable, uint64_t size)
{
	int rc = json_file_end(j);
	if (!rc)
		rc = json_text(j, j->entries++ ? "," : "{\"entries\":[");
	if (rc)
		return rc;
	if (kind == 'd') {
		rc = json_text(j, "{\"path\":\"");
		if (!rc)
			rc = json_text(j, path);
		if (!rc)
			rc = json_text(j, "\",\"type\":\"directory\"}");
		return rc;
	}
	memcpy(j->path, path, strlen(path) + 1);
	j->size = size;
	j->executable = executable;
	j->blocks = 0;
	j->pending = 1;
	xf_sha256_init(&j->file_hash);
	return json_text(j, "{\"blocks\":[");
}
static int json_block(struct manifest *j, uint32_t n, const unsigned char digest[32], const unsigned char cipher[32])
{
	int rc = json_text(j, j->blocks++ ? ",{\"cipherSha256\":\"" : "{\"cipherSha256\":\"");
	if (!rc)
		rc = json_hex(j, cipher);
	if (!rc)
		rc = json_text(j, "\",\"sha256\":\"");
	if (!rc)
		rc = json_hex(j, digest);
	if (!rc)
		rc = json_text(j, "\",\"size\":");
	if (!rc)
		rc = json_num(j, n);
	if (!rc)
		rc = json_text(j, "}");
	return rc;
}
static int json_end(struct manifest *j, const char *root, char kind)
{
	int rc = json_file_end(j);
	if (!rc)
		rc = json_text(j, kind == 'd' ? "],\"kind\":\"directory\",\"rootName\":\"" :
						"],\"kind\":\"file\",\"rootName\":\"");
	if (!rc)
		rc = json_text(j, root);
	if (!rc)
		rc = json_text(j, "\",\"v\":1}");
	return rc;
}
static void cipher_digest(const unsigned char *cipher, size_t n, const unsigned char tag[16], unsigned char out[32])
{
	struct xf_sha256_ctx sha;
	xf_sha256_init(&sha);
	xf_sha256_update(&sha, cipher, n);
	xf_sha256_update(&sha, tag, 16);
	xf_sha256_final(&sha, out);
}

struct stream {
	int fd;
	unsigned char *buf, dk[32], mk[32], id[32];
	uint64_t seq, bytes;
	uint32_t count, metadata;
	struct xf_sha256_ctx sha;
	struct manifest json;
	unsigned char cipher[32];
};
static int stream_init(struct stream *s, int fd, const struct record *r)
{
	memset(s, 0, sizeof(*s));
	s->fd = fd;
	memcpy(s->id, r->item.share, 16);
	memcpy(s->id + 16, r->item.version, 16);
	s->buf = malloc(XV_CHUNK);
	if (!s->buf)
		return 7;
	xf_sha256_init(&s->sha);
	if (xf_hkdf(s->id, sizeof(s->id), r->key, 32, "XFile:v1:manifest", 17, s->mk, 32) ||
	    xf_hkdf(s->id, sizeof(s->id), r->key, 32, "XFile:v1:contents", 17, s->dk, 32)) {
		free(s->buf);
		return 7;
	}
	return 0;
}
static void stream_clear(struct stream *s)
{
	if (s->json.p) {
		xf_wipe(s->json.p, s->json.n);
		free(s->json.p);
	}
	xf_wipe(s->buf, XV_CHUNK);
	free(s->buf);
	xf_wipe(s, sizeof(*s));
}
static void frame_params(struct stream *s, unsigned char type, uint32_t n, unsigned char ad[50], unsigned char nonce[12])
{
	ad[0] = 1;
	memcpy(ad + 1, s->id, 32);
	ad[33] = type;
	put64(ad + 34, s->seq);
	put32(ad + 42, n);
	memcpy(ad + 46, "XFO1", 4);
	memset(nonce, 0, 4);
	put64(nonce + 4, s->seq++);
}
static int hash_frame(struct stream *s, unsigned char type, uint32_t n)
{
	unsigned char h[5];
	h[0] = type;
	if (type == 'E') {
		unsigned char normalized[XV_PATH * 4];
		size_t bytes;
		if (n < 10 || xfu_nfd_path(s->buf + 10, n - 10, normalized, sizeof(normalized), &bytes))
			return 6;
		put32(h + 1, (uint32_t)(10 + bytes));
		xf_sha256_update(&s->sha, h, 5);
		xf_sha256_update(&s->sha, s->buf, 10);
		xf_sha256_update(&s->sha, normalized, bytes);
	} else {
		put32(h + 1, n);
		xf_sha256_update(&s->sha, h, 5);
		xf_sha256_update(&s->sha, s->buf, n);
	}
	return 0;
}
static int emit(struct stream *s, unsigned char type, uint32_t n)
{
	unsigned char h[5], ad[50], nonce[12], tag[16];
	if ((type == 'E' || type == 'B') && hash_frame(s, type, n))
		return 6;
	if (s->fd < 0)
		return 0;
	h[0] = type;
	put32(h + 1, n);
	frame_params(s, type, n, ad, nonce);
	if (xf_seal(type == 'B' ? s->dk : s->mk, nonce, ad, sizeof(ad), s->buf, n, s->buf, tag))
		return 7;
	if (type == 'B')
		cipher_digest(s->buf, n, tag, s->cipher);
	if (write_all(s->fd, h, 5) || write_all(s->fd, s->buf, n) || write_all(s->fd, tag, 16))
		return 7;
	return 0;
}
static int take_frame(struct stream *s, unsigned char *type, uint32_t *n)
{
	unsigned char h[5], ad[50], nonce[12], tag[16];
	if (read_all(s->fd, h, 5))
		return 6;
	*type = h[0];
	*n = get32(h + 1);
	if (*n > XV_CHUNK || (*type == 'E' && (*n < 10 || *n >= 10 + XV_PATH)) ||
	    (*type == 'Z' && *n != 32) || (*type != 'E' && *type != 'M' && *type != 'Z' && *type != 'B'))
		return 6;
	frame_params(s, *type, *n, ad, nonce);
	if (read_all(s->fd, s->buf, *n) || read_all(s->fd, tag, 16))
		return 6;
	if (*type == 'B')
		cipher_digest(s->buf, *n, tag, s->cipher);
	if (xf_open(*type == 'B' ? s->dk : s->mk, nonce, ad, sizeof(ad), s->buf, *n, tag, s->buf))
		return 6;
	if ((*type == 'B' || *type == 'E') && hash_frame(s, *type, *n))
		return 6;
	return 0;
}
struct names {
	char **v;
	size_t n;
};
static int compare_name(const void *a, const void *b)
{
	return xfu_cmp_path(*(const char *const *)a, *(const char *const *)b);
}
static void free_names(struct names *names)
{
	size_t i;
	for (i = 0; i < names->n; i++)
		free(names->v[i]);
	free(names->v);
}
static int child_names(int fd, struct names *names)
{
	struct dirent *e;
	int clone = openat(fd, ".", DIRFLAGS), rc = 0;
	DIR *d;
	size_t cap = 0, bytes = 0, i;
	memset(names, 0, sizeof(*names));
	if (clone < 0)
		return 7;
	d = fdopendir(clone);
	if (!d) {
		close(clone);
		return 7;
	}
	for (;;) {
		size_t n;
		errno = 0;
		e = readdir(d);
		if (!e) {
			if (errno)
				rc = 7;
			break;
		}
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		n = strlen(e->d_name);
		if (!xfu_valid_component(e->d_name, n) ||
		    (bytes += n + 1) > XV_MAX_MANIFEST || names->n >= XV_MAX_ITEMS) {
			rc = 2;
			break;
		}
		if (names->n == cap) {
			char **v;
			cap = cap ? cap * 2 : 16;
			v = realloc(names->v, cap * sizeof(*v));
			if (!v) {
				rc = 7;
				break;
			}
			names->v = v;
		}
		names->v[names->n] = strdup(e->d_name);
		if (!names->v[names->n]) {
			rc = 7;
			break;
		}
		names->n++;
	}
	closedir(d);
	if (!rc && names->n > 1) {
		qsort(names->v, names->n, sizeof(*names->v), compare_name);
		for (i = 1; i < names->n; i++)
			if (!xfu_cmp_path(names->v[i - 1], names->v[i])) {
				rc = 3;
				break;
			}
	}
	if (rc)
		free_names(names);
	return rc;
}
static int same_stat(const struct stat *a, const struct stat *b)
{
#ifdef __APPLE__
# define XF_MTIME st_mtimespec
# define XF_CTIME st_ctimespec
#else
# define XF_MTIME st_mtim
# define XF_CTIME st_ctim
#endif
	return a->st_ino == b->st_ino && a->st_dev == b->st_dev && a->st_mode == b->st_mode &&
	       a->st_size == b->st_size && a->XF_MTIME.tv_sec == b->XF_MTIME.tv_sec &&
	       a->XF_MTIME.tv_nsec == b->XF_MTIME.tv_nsec && a->XF_CTIME.tv_sec == b->XF_CTIME.tv_sec &&
	       a->XF_CTIME.tv_nsec == b->XF_CTIME.tv_nsec;
}
static int scan_node(struct stream *s, int parent, const char *leaf, char *rel, size_t off, unsigned depth, char *kind)
{
	struct stat before, after, named;
	char type;
	size_t n = 10 + off;
	uint64_t size;
	int fd, rc;
	if (depth > 128 || off >= XV_PATH || ++s->count > XV_MAX_ITEMS ||
	    (s->metadata += (uint32_t)n) > XV_MAX_MANIFEST)
		return 2;
	if (fstatat(parent, leaf, &named, AT_SYMLINK_NOFOLLOW))
		return 7;
	if (!S_ISREG(named.st_mode) && !S_ISDIR(named.st_mode))
		return 2;
	fd = openat(parent, leaf, S_ISDIR(named.st_mode) ? DIRFLAGS : FILEFLAGS);
	if (fd < 0)
		return 7;
	if (fstat(fd, &before) || !same_stat(&named, &before)) {
		rc = 3;
		goto out;
	}
	type = S_ISREG(before.st_mode) ? 'f' : 'd';
	size = type == 'd' ? 0 : (uint64_t)before.st_size;
	if (kind)
		*kind = type;
	if (size > XV_MAX_FILE || s->bytes > XV_MAX_TREE - size) {
		rc = 2;
		goto out;
	}
	s->bytes += size;
	s->buf[0] = type;
	s->buf[1] = type == 'f' && (before.st_mode & 0111) ? 1 : 0;
	put64(s->buf + 2, size);
	memcpy(s->buf + 10, rel, off);
	if (s->fd >= 0) {
		rc = json_entry(&s->json, rel, type, s->buf[1], size);
		if (rc)
			goto out;
	}
	rc = emit(s, 'E', (uint32_t)n);
	if (rc)
		goto out;
	if (type == 'f') {
		while (size) {
			unsigned char plain[32];
			uint32_t block = size > XV_CHUNK ? XV_CHUNK : (uint32_t)size;
			if (read_all(fd, s->buf, block)) {
				rc = 3;
				goto out;
			}
			if (s->fd >= 0) {
				xf_sha256(s->buf, block, plain);
				xf_sha256_update(&s->json.file_hash, s->buf, block);
			}
			rc = emit(s, 'B', block);
			if (!rc && s->fd >= 0)
				rc = json_block(&s->json, block, plain, s->cipher);
			if (rc)
				goto out;
			size -= block;
		}
		if (!eof(fd)) {
			rc = 3;
			goto out;
		}
	} else {
		struct names names;
		size_t i;
		rc = child_names(fd, &names);
		if (rc)
			goto out;
		for (i = 0; i < names.n; i++) {
			size_t start = off + (off ? 1 : 0), len = strlen(names.v[i]);
			if (start + len >= XV_PATH) {
				rc = 2;
				break;
			}
			if (off)
				rel[off] = '/';
			memcpy(rel + start, names.v[i], len + 1);
			rc = scan_node(s, fd, names.v[i], rel, start + len, depth + 1, NULL);
			rel[off] = 0;
			if (rc)
				break;
		}
		free_names(&names);
	}
	if (!rc && (fstat(fd, &after) || !same_stat(&before, &after) ||
		    fstatat(parent, leaf, &after, AT_SYMLINK_NOFOLLOW) || !same_stat(&before, &after)))
		rc = 3;
out:
	close(fd);
	return rc;
}
static int snapshot(int parent, const char *leaf, struct record *r, int fd, unsigned char digest[32], char *kind, uint64_t *bytes)
{
	struct stream s;
	char path[XV_PATH] = { 0 };
	int rc = stream_init(&s, fd, r);
	if (rc)
		return rc;
	rc = scan_node(&s, parent, leaf, path, 0, 0, kind);
	if (!rc && fd >= 0) {
		size_t off = 0;
		rc = json_end(&s.json, r->item.path, *kind);
		while (!rc && off < s.json.n) {
			uint32_t n = s.json.n - off > XV_CHUNK ? XV_CHUNK : (uint32_t)(s.json.n - off);
			memcpy(s.buf, s.json.p + off, n);
			rc = emit(&s, 'M', n);
			off += n;
		}
	}
	if (!rc) {
		xf_sha256_final(&s.sha, digest);
		memcpy(s.buf, digest, 32);
		rc = emit(&s, 'Z', 32);
		*bytes = s.bytes;
	}
	stream_clear(&s);
	return rc;
}
int xv_preview(const struct xv_ctx *c, const char *path, struct xv_summary *stats)
{
	struct record placeholder = { 0 };
	struct stream stream;
	char rel[XV_PATH] = { 0 }, leaf[256], kind;
	int root, parent, rc;
	if (!xv_path_ok(path))
		return 2;
	root = open(c->root, DIRFLAGS);
	if (root < 0)
		return 7;
	parent = parent_at(root, path, 0, leaf);
	close(root);
	if (parent < 0)
		return 7;
	rc = stream_init(&stream, -1, &placeholder);
	if (!rc) {
		rc = scan_node(&stream, parent, leaf, rel, 0, 0, &kind);
		if (!rc) {
			stats->entries = stream.count;
			stats->bytes = stream.bytes;
		}
		stream_clear(&stream);
	}
	close(parent);
	return rc;
}
static int key_in(const unsigned char keys[][32], size_t n, const unsigned char key[32])
{
	size_t i;
	for (i = 0; i < n; i++)
		if (!memcmp(keys[i], key, 32))
			return 1;
	return 0;
}
static int key_cmp(const void *a, const void *b)
{
	return memcmp(a, b, 32);
}
static size_t canonical_keys(unsigned char a[][32], size_t n)
{
	size_t i, w = 0;
	qsort(a, n, 32, key_cmp);
	for (i = 0; i < n; i++) {
		if (!w || memcmp(a[i], a[w - 1], 32)) {
			if (w != i)
				memcpy(a[w], a[i], 32);
			w++;
		}
	}
	return w;
}
/* The durable intent is the commit point. Each record and its audit event
 * can then be replayed exactly once. Readers never see a subset of grants. */
static int recover_pair(struct locked *l)
{
	struct record r;
	unsigned char *intent = NULL;
	size_t size = 0, off;
	int rc = xfa_open_blob(l->dir, l->ctx->wrap, PAIR_INTENT,
			       PAIR_HEADER + PAIR_ENTRY * XV_PAIR_MAX, &intent, &size);
	if (rc == 5)
		return 0;
	if (rc)
		return rc;
	if (size <= PAIR_HEADER || (size - PAIR_HEADER) % PAIR_ENTRY || memcmp(intent, "XPG1", 4)) {
		rc = 6;
		goto out;
	}
	for (off = PAIR_HEADER; off < size; off += PAIR_ENTRY) {
		const unsigned char *row = intent + off;
		uint64_t epoch = get64(row + 32);
		char file[36];
		objname(file, 'm', row);
		rc = get_record(l, file, &r);
		if (rc)
			goto out;
		if (r.item.received || r.item.kind != 'd' || memcmp(r.item.version, row + 16, 16) ||
		    epoch == UINT64_MAX) {
			rc = 6;
			goto out;
		}
		if (r.item.epoch == epoch + 1 &&
		    key_in((const unsigned char (*)[32])r.acl, r.n, intent + 4))
			continue;
		if (r.item.epoch != epoch || r.n >= XV_ACL ||
		    key_in((const unsigned char (*)[32])r.acl, r.n, intent + 4)) {
			rc = 6;
			goto out;
		}
		r.link_default = 0;
		memcpy(r.acl[r.n++], intent + 4, 32);
		canonical_keys(r.acl, r.n);
		r.item.epoch++;
		rc = put_record(l, &r);
		if (rc)
			goto out;
	}
	if (unlinkat(l->dir, PAIR_INTENT, 0) || fsync(l->dir))
		rc = 7;
out:
	xf_wipe(&r, sizeof(r));
	xf_wipe(intent, size);
	free(intent);
	return rc;
}

int xv_pair_grant(const struct xv_ctx *ctx, const struct xv_item *offers, size_t count,
		  const unsigned char pub[32])
{
	unsigned char intent[PAIR_HEADER + PAIR_ENTRY * XV_PAIR_MAX];
	struct locked l;
	struct record r;
	size_t size = PAIR_HEADER, i;
	int rc;
	if (!offers || !count || count > XV_PAIR_MAX || !pub)
		return 2;
	rc = enter(&l, ctx, 1);
	if (rc)
		return rc;
	memcpy(intent, "XPG1", 4);
	memcpy(intent + 4, pub, 32);
	for (i = 0; i < count; i++) {
		const struct xv_item *offer = &offers[i];
		char name[36];
		size_t j;
		objname(name, 'm', offer->share);
		rc = get_record(&l, name, &r);
		if (rc)
			goto out;
		if (r.item.kind != 'd' || r.item.received || timed_out(r.item.expires) ||
		    strcmp(r.item.path, offer->path) || memcmp(r.item.version, offer->version, 16)) {
			rc = 3;
			goto out;
		}
		for (j = 0; j < i; j++)
			if (!memcmp(offer->share, offers[j].share, 16)) {
				rc = 2;
				goto out;
			}
		if (key_in((const unsigned char (*)[32])r.acl, r.n, pub))
			continue; /* Already authorized. No write, epoch or audit event. */
		if (r.item.epoch != offer->epoch || r.n == XV_ACL || r.item.epoch == UINT64_MAX) {
			rc = 3;
			goto out;
		}
		memcpy(intent + size, offer->share, 16);
		memcpy(intent + size + 16, offer->version, 16);
		put64(intent + size + 32, offer->epoch);
		size += PAIR_ENTRY;
	}
	if (size != PAIR_HEADER) {
		rc = xfa_save_blob(l.dir, ctx->wrap, PAIR_INTENT, intent, size);
		if (!rc)
			rc = recover_pair(&l);
	}
out:
	leave(&l);
	xf_wipe(intent, sizeof(intent));
	xf_wipe(&r, sizeof(r));
	return rc;
}

int xv_add_via(const struct xv_ctx *c, const char *path, const unsigned char (*acl)[32], size_t n,
	       int replace_acl, uint64_t expires, int set_expiry, int dry_run,
	       const unsigned char (*via)[32], size_t nvia, int replace_via)
{
	struct locked l;
	struct record r, old;
	unsigned char second[32];
	char obj[36] = { 0 }, oldobj[36], leaf[256], kind;
	uint64_t bytes;
	int rc, found = 0, root = -1, parent = -1, fd = -1, created = 0, committed = 0;
	memset(&r, 0, sizeof(r));
	memset(&old, 0, sizeof(old));
	if (!xv_path_ok(path) || n > XV_ACL || (n && !acl) || nvia > XV_ACL || (nvia && !via))
		return 2;
	rc = enter(&l, c, 1);
	if (rc)
		return rc;
	rc = lookup(&l, path, &old, &found);
	if (rc)
		goto out;
	if (found && old.item.received) {
		rc = 3;
		goto out;
	}
	root = open(c->root, DIRFLAGS);
	if (root < 0 || (parent = parent_at(root, path, 0, leaf)) < 0) {
		rc = 7;
		goto out;
	}
	if (found)
		r = old;
	else if (xf_random(r.item.share, 16)) {
		rc = 7;
		goto out;
	}
	if (!found) {
		struct record check;
		char m[36];
		objname(m, 'm', r.item.share);
		rc = get_record(&l, m, &check);
		xf_wipe(&check, sizeof(check));
		if (rc != 5) {
			rc = rc ? rc : 7;
			goto out;
		}
	}
	rc = 7;
	if (xf_random(r.item.version, 16) || xf_random(r.key, 32))
		goto out;
	memcpy(r.item.path, path, strlen(path) + 1);
	if (replace_acl) {
		memset(r.acl, 0, sizeof(r.acl));
		if (n)
			memcpy(r.acl, acl, n * 32);
		r.n = (unsigned)canonical_keys(r.acl, n);
	}
	if (replace_via) {
		size_t i;
		for (i = 0; i < nvia; i++)
			if (!key_in((const unsigned char(*)[32])r.acl, r.n, via[i])) {
				rc = 2;
				goto out;
			}
		if (nvia)
			memcpy(r.via, via, nvia * 32);
		r.nvia = (unsigned)canonical_keys(r.via, nvia);
	} else if (replace_acl) {
		unsigned i, w = 0;
		for (i = 0; i < r.nvia; i++)
			if (key_in((const unsigned char(*)[32])r.acl, r.n, r.via[i])) {
				if (w != i)
					memcpy(r.via[w], r.via[i], 32);
				w++;
			}
		r.nvia = w;
	}
	if (set_expiry)
		r.item.expires = expires;
	if (!dry_run) {
		objname(obj, 'v', r.item.version);
		fd = openat(l.dir, obj, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
		if (fd < 0)
			goto out;
		created = 1;
	}
	rc = snapshot(parent, leaf, &r, fd, r.digest, &r.item.kind, &r.item.bytes);
	if (rc || dry_run)
		goto out;
	rc = snapshot(parent, leaf, &r, -1, second, &kind, &bytes);
	if (rc || memcmp(second, r.digest, 32) || kind != r.item.kind || bytes != r.item.bytes) {
		if (!rc)
			rc = 3;
		goto out;
	}
	if (found && !timed_out(old.item.expires) && !memcmp(old.digest, r.digest, 32)) {
		memcpy(r.item.version, old.item.version, 16);
		memcpy(r.key, old.key, 32);
	} else if (fsync(fd) || fsync(l.dir)) {
		rc = 7;
		goto out;
	}

	/* Refreshes preserve earlier privacy choices, including legacy records.
	 * Local-only and explicit recipient/delegate changes withdraw defaults. */
	if (replace_acl || replace_via)
		r.link_default = 0;
	else if (!found && r.item.kind == 'd')
		r.link_default = 1;
	if (r.item.kind != 'd')
		r.link_default = 0;
	if (found && r.link_default == old.link_default &&
	    r.item.expires == old.item.expires && r.n == old.n && r.nvia == old.nvia &&
	    !memcmp(r.via, old.via, r.nvia * 32) &&
	    !memcmp(r.acl, old.acl, r.n * 32) && !memcmp(old.item.version, r.item.version, 16)) {
		rc = 0;
		goto out;
	}
	if (r.item.epoch == UINT64_MAX) {
		rc = 6;
		goto out;
	}
	r.item.epoch++;
	rc = put_record(&l, &r);
	/* On directory fsync failure a rename may already be visible. Keep the
	 * new object in that ambiguous case rather than orphaning a live record. */
	committed = !found || memcmp(old.item.version, r.item.version, 16);
	if (!rc && found && committed) {
		objname(oldobj, 'v', old.item.version);
		if (unlinkat(l.dir, oldobj, 0) && errno != ENOENT)
			rc = 7;
	}
out:
	if (fd >= 0)
		close(fd);
	if (created && !committed)
		unlinkat(l.dir, obj, 0);
	if (parent >= 0)
		close(parent);
	if (root >= 0)
		close(root);
	leave(&l);
	xf_wipe(&r, sizeof(r));
	xf_wipe(&old, sizeof(old));
	return rc;
}
int xv_add(const struct xv_ctx *c, const char *path, const unsigned char (*acl)[32], size_t n,
	   int replace_acl, uint64_t expires, int set_expiry, int dry_run)
{
	return xv_add_via(c, path, acl, n, replace_acl, expires, set_expiry, dry_run, NULL, 0, 0);
}
static int erase_as(struct locked *l, const char *name, struct record *r, struct xv_summary *summary, const char *operation)
{
	char obj[36];
	unsigned char absent[32] = { 0 };
	int deleted, rc = audit_begin(l, r, operation, 'D', XV_AUDIT_REMOVED, absent);
	if (rc)
		return rc;
	objname(obj, 'v', r->item.version);
	deleted = unlinkat(l->dir, name, 0) || fsync(l->dir);
	rc = audit_replay(l);
	if (rc || deleted)
		return rc ? rc : 7;
	if (unlinkat(l->dir, obj, 0) && errno != ENOENT)
		return 7;
	if (summary) {
		summary->entries++;
		summary->bytes += r->item.bytes;
		if (r->item.received)
			summary->subscriptions++;
		else
			summary->publications++;
	}
	return 0;
}
static int erase_record(struct locked *l, const char *name, struct record *r, void *summary)
{
	return erase_as(l, name, r, summary, r->item.received ? "unsubscribe" : "unpublish");
}
int xv_del_report(const struct xv_ctx *c, const char *path, struct xv_summary *summary)
{
	struct locked l;
	struct record r;
	char name[36];
	int rc, found = 0;
	if (!xv_stored_path_ok(path))
		return 2;
	rc = enter(&l, c, 1);
	if (rc)
		return rc;
	{
		unsigned char generation[16];
		rc = transfer_generation(&l, generation, 1);
	}
	if (!rc)
		rc = lookup(&l, path, &r, &found);
	if (!rc && found) {
		objname(name, 'm', r.item.share);
		rc = erase_record(&l, name, &r, summary);
	}
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
int xv_del(const struct xv_ctx *c, const char *path)
{
	return xv_del_report(c, path, NULL);
}
int xv_clean_report(const struct xv_ctx *c, struct xv_summary *summary)
{
	struct locked l;
	int rc = enter(&l, c, 1);
	if (rc)
		return rc;
	{
		unsigned char generation[16];
		rc = transfer_generation(&l, generation, 1);
	}
	if (!rc)
		rc = records(&l, erase_record, summary);
	leave(&l);
	return rc;
}
int xv_clean(const struct xv_ctx *c)
{
	return xv_clean_report(c, NULL);
}
static int authorize(struct locked *l, const unsigned char peer[32], const unsigned char share[16],
		     const unsigned char version[16], uint64_t epoch, struct record *r)
{
	char name[36];
	int rc;
	if (!peer)
		return 5;
	objname(name, 'm', share);
	rc = get_record(l, name, r);
	if (rc)
		return rc;
	return visible(l->ctx, r, peer) && !memcmp(version, r->item.version, 16) && epoch == r->item.epoch ? 0 : 5;
}
int xv_allowed(const struct xv_ctx *c, const unsigned char peer[32], const unsigned char share[16],
	       const unsigned char version[16], uint64_t epoch)
{
	struct locked l;
	struct record r;
	int rc = enter(&l, c, 0);
	if (rc)
		return rc;
	rc = authorize(&l, peer, share, version, epoch, &r);
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
int xv_export(const struct xv_ctx *c, const unsigned char peer[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, int *fd, unsigned char key[32])
{
	struct locked l;
	struct record r;
	char obj[36];
	struct stat st;
	int rc = enter(&l, c, 0);
	if (rc)
		return rc;
	*fd = -1;
	rc = authorize(&l, peer, share, version, epoch, &r);
	if (!rc) {
		objname(obj, 'v', version);
		*fd = openat(l.dir, obj, FILEFLAGS);
		if (*fd < 0 || fstat(*fd, &st) || !S_ISREG(st.st_mode)) {
			if (*fd >= 0)
				close(*fd);
			*fd = -1;
			rc = 7;
		} else
			memcpy(key, r.key, 32);
	}
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
struct member {
	char *path;
	char kind;
};
static int member_cmp(const void *a, const void *b)
{
	return xfu_cmp_path(((const struct member *)a)->path, ((const struct member *)b)->path);
}
static int check_tree(struct member *m, size_t n)
{
	size_t i;
	qsort(m, n, sizeof(*m), member_cmp);
	for (i = 0; i < n; i++) {
		char parent[XV_PATH], *slash;
		struct member key, *match;
		if (i && !xfu_cmp_path(m[i - 1].path, m[i].path))
			return 6;
		if (!*m[i].path)
			continue;
		memcpy(parent, m[i].path, strlen(m[i].path) + 1);
		slash = strrchr(parent, '/');
		if (slash)
			*slash = 0;
		else
			parent[0] = 0;
		key.path = parent;
		match = bsearch(&key, m, n, sizeof(*m), member_cmp);
		if (!match || match->kind != 'd' || strcmp(match->path, parent))
			return 6;
	}
	return 0;
}
/* Decrypt and verify all frames even when sealed-only. Plaintext is written
 * only to a private staging inode/directory if the caller requested apply. */
static int extract(int fd, struct record *r, int stage, const char *name)
{
	struct stream s;
	struct member *members = NULL;
	size_t cap = 0, nm = 0, i, json_pos = 0;
	int rc, tree = -1, current = -1;
	unsigned char type;
	uint64_t remaining = 0;
	uint32_t n;
	rc = stream_init(&s, fd, r);
	if (rc)
		return rc;
	for (;;) {
		char path[XV_PATH], leaf[256], kind;
		uint64_t size;
		int parent, mode;
		rc = take_frame(&s, &type, &n);
		if (rc)
			break;
		if (json_pos && type != 'M' && type != 'Z') {
			rc = 6;
			break;
		}
		if (type == 'B') {
			unsigned char plain[32];
			uint32_t required = remaining > XV_CHUNK ? XV_CHUNK : (uint32_t)remaining;
			if (!required || n != required) {
				rc = 6;
				break;
			}
			xf_sha256(s.buf, n, plain);
			xf_sha256_update(&s.json.file_hash, s.buf, n);
			rc = json_block(&s.json, n, plain, s.cipher);
			if (rc)
				break;
			if (current >= 0 && write_all(current, s.buf, n)) {
				rc = 7;
				break;
			}
			remaining -= n;
			continue;
		}
		if (remaining) {
			rc = 6;
			break;
		}
		if (current >= 0) {
			if (fsync(current)) {
				rc = 7;
				break;
			}
			close(current);
			current = -1;
		}
		if (type == 'M') {
			if (!nm || !n) {
				rc = 6;
				break;
			}
			if (!json_pos) {
				rc = json_end(&s.json, r->item.path, r->item.kind);
				if (rc)
					break;
			}
			if (n > s.json.n - json_pos || memcmp(s.json.p + json_pos, s.buf, n)) {
				rc = 6;
				break;
			}
			json_pos += n;
			continue;
		}
		if (type == 'Z') {
			if (!json_pos || json_pos != s.json.n) {
				rc = 6;
				break;
			}
			xf_sha256_final(&s.sha, r->digest);
			if (memcmp(s.buf, r->digest, 32) || !eof(fd) || !nm || s.bytes != r->item.bytes)
				rc = 6;
			else
				rc = check_tree(members, nm);
			if (!rc && tree >= 0 && fsync(tree))
				rc = 7;
			break;
		}
		size = n - 10;
		memcpy(path, s.buf + 10, (size_t)size);
		path[size] = 0;
		kind = (char)s.buf[0];
		mode = s.buf[1];
		remaining = get64(s.buf + 2);
		if ((kind != 'd' && kind != 'f') || mode > 1 || (kind == 'd' && (remaining || mode)) ||
		    remaining > XV_MAX_FILE || s.bytes > XV_MAX_TREE - remaining || memchr(path, 0, (size_t)size) ||
		    (nm ? (!xv_path_ok(path) || r->item.kind != 'd') : (*path || kind != r->item.kind)) ||
		    nm >= XV_MAX_ITEMS || (s.metadata += n) > XV_MAX_MANIFEST) {
			rc = 6;
			break;
		}
		s.bytes += remaining;
		rc = json_entry(&s.json, path, kind, mode, remaining);
		if (rc)
			break;
		if (nm == cap) {
			struct member *v;
			cap = cap ? cap * 2 : 16;
			v = realloc(members, cap * sizeof(*v));
			if (!v) {
				rc = 7;
				break;
			}
			members = v;
		}
		members[nm].path = strdup(path);
		if (!members[nm].path) {
			rc = 7;
			break;
		}
		members[nm++].kind = kind;
		if (stage < 0)
			continue;
		if (*path)
			parent = parent_at(tree, path, 0, leaf);
		else {
			parent = openat(stage, ".", DIRFLAGS);
			memcpy(leaf, name, strlen(name) + 1);
		}
		if (parent < 0) {
			rc = 6;
			break;
		}
		if (kind == 'd') {
			if (mkdirat(parent, leaf, 0700))
				rc = errno == EEXIST ? 6 : 7;
			if (!rc && !*path && (tree = openat(parent, leaf, DIRFLAGS)) < 0)
				rc = 7;
		} else {
			current = openat(parent, leaf, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, mode ? 0700 : 0600);
			if (current < 0)
				rc = errno == EEXIST ? 6 : 7;
		}
		if (!rc && fsync(parent))
			rc = 7;
		close(parent);
		if (rc)
			break;
	}
	if (current >= 0)
		close(current);
	if (tree >= 0)
		close(tree);
	for (i = 0; i < nm; i++)
		free(members[i].path);
	free(members);
	stream_clear(&s);
	return rc;
}
/* Only deletes private staging data or a previously verified demoted version. */
static int remove_tree(int parent, const char *name, unsigned depth)
{
	struct stat st;
	int fd, rc = 0;
	DIR *d;
	struct dirent *e;
	if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW))
		return errno == ENOENT ? 0 : 7;
	if (!S_ISDIR(st.st_mode))
		return unlinkat(parent, name, 0) ? 7 : 0;
	if (depth > 129 || (fd = openat(parent, name, DIRFLAGS)) < 0)
		return 7;
	d = fdopendir(fd);
	if (!d) {
		close(fd);
		return 7;
	}
	for (;;) {
		errno = 0;
		e = readdir(d);
		if (!e) {
			if (errno)
				rc = 7;
			break;
		}
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		rc = remove_tree(fd, e->d_name, depth + 1);
		if (rc)
			break;
	}
	closedir(d);
	return rc ? rc : (unlinkat(parent, name, AT_REMOVEDIR) ? 7 : 0);
}
static int move_private(int stage, const char *name, int parent, const char *leaf, int exchange)
{
#if defined(__linux__) && defined(SYS_renameat2)
	return (int)syscall(SYS_renameat2, stage, name, parent, leaf, exchange ? 2U : 1U);
#elif defined(__APPLE__)
	return renameatx_np(stage, name, parent, leaf, exchange ? RENAME_SWAP : RENAME_EXCL);
#else
	(void)stage;
	(void)name;
	(void)parent;
	(void)leaf;
	(void)exchange;
	errno = ENOTSUP;
	return -1;
#endif
}
static int copy_cipher(int in, int out, uint64_t plaintext)
{
	unsigned char buf[65536];
	uint64_t used = 0;
	/* Metadata, entry tags and the final frame. Tiny files can each contribute
	 * one partial block; the file count is bounded independently. */
	uint64_t max = plaintext + 2ULL * XV_MAX_MANIFEST + 2ULL * XV_MAX_ITEMS * 21 + 4 * 21 +
		       (plaintext / XV_CHUNK + 2) * 21 + 32;
	for (;;) {
		ssize_t n = read(in, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return 7;
		if (!n)
			return 0;
		used += (size_t)n;
		if (used > max)
			return 6;
		if (write_all(out, buf, (size_t)n))
			return 7;
	}
}
static int current_matches(int parent, const char *leaf, struct record *r, const unsigned char want[32])
{
	unsigned char hash[32];
	char kind;
	uint64_t bytes;
	int rc = snapshot(parent, leaf, r, -1, hash, &kind, &bytes);
	return rc ? rc : (memcmp(want, hash, 32) ? 3 : 0);
}
static int receive_impl(const struct xv_ctx *c, const unsigned char owner[32], const struct xv_item *item,
			const unsigned char key[32], int input_fd, int sealed, xv_guard guard, void *data, int require_existing)
{
	struct locked l;
	struct record old, r, existing;
	char tree[36] = { 0 }, pending[36], journal[36], spool[36] = { 0 }, obj[36], meta[36], leaf[256], oldobj[36];
	int rc, found = 0, root = -1, parent = -1, fd = -1, has = 0, stage_safe = 0, spool_open = 0, swapped = 0;
	int same = 0, linked = 0, writing_record = 0, journaled = 0, guard_held = 0, ready = 0;
	struct stat st;
	memset(&r, 0, sizeof(r));
	memset(&old, 0, sizeof(old));
	if (!item || !owner || (!require_existing && !key) || !memchr(item->path, 0, sizeof(item->path)) ||
	    !xv_path_ok(item->path) || item->bytes > XV_MAX_TREE || !item->epoch ||
	    (item->kind != 'f' && item->kind != 'd') || (!sealed && !guard))
		return 2;
	if (timed_out(item->expires))
		return 5;
	rc = enter(&l, c, 1);
	if (rc)
		return rc;
	if (c->transfer) {
		unsigned char generation[16];
		rc = transfer_generation(&l, generation, 0);
		if (!rc && memcmp(generation, c->transfer->generation, 16))
			rc = 5;
		if (rc)
			goto out;
	}
	rc = lookup(&l, item->path, &old, &found);
	if (rc)
		goto out;
	objname(meta, 'm', item->share);
	if (require_existing && (!found || !old.item.received || old.item.epoch != item->epoch ||
				 memcmp(old.item.version, item->version, 16) || old.item.bytes != item->bytes ||
				 old.item.kind != item->kind || old.item.expires != item->expires ||
				 memcmp(old.owner, owner, 32) || memcmp(old.item.share, item->share, 16) ||
				 timed_out(old.item.expires))) {
		rc = 5;
		goto out;
	}
	if (found) {
		if (!old.item.received || memcmp(old.owner, owner, 32) || memcmp(old.item.share, item->share, 16)) {
			rc = 3;
			goto out;
		}
		if (old.item.epoch > item->epoch) {
			rc = 5;
			goto out;
		}
		same = !memcmp(old.item.version, item->version, 16);
		if ((old.item.epoch == item->epoch && !same) || (same && key && memcmp(key, old.key, 32))) {
			rc = 6;
			goto out;
		}
		r = old;
	} else {
		rc = get_record(&l, meta, &existing);
		xf_wipe(&existing, sizeof(existing));
		if (rc != 5) {
			if (!rc)
				rc = 3;
			goto out;
		}
	}
	r.item = *item;
	r.item.received = 1;
	memcpy(r.owner, owner, 32);
	memcpy(r.item.owner, owner, 32);
	if (key)
		memcpy(r.key, key, 32);
	objname(obj, 'v', item->version);
	objname(pending, 'p', item->share);
	objname(journal, 'j', item->share);
	if (newname(spool, 't') || newname(tree, 's')) {
		rc = 7;
		goto out;
	}
	if (require_existing) {
		fd = openat(l.dir, obj, FILEFLAGS);
		if (fd < 0) {
			rc = errno == ENOENT ? 5 : 7;
			goto out;
		}
		if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
			rc = 6;
			goto out;
		}
		if (!sealed && old.has_applied && !memcmp(old.applied, old.digest, 32)) {
			int wt = open(c->root, DIRFLAGS);
			int dir = wt < 0 ? -1 : parent_at(wt, item->path, 0, leaf);
			if (dir >= 0) {
				ready = !fstatat(dir, leaf, &st, AT_SYMLINK_NOFOLLOW);
				close(dir);
			}
			if (wt >= 0)
				close(wt);
		}
	} else {
		fd = openat(l.dir, spool, O_EXCL | O_CREAT | O_RDWR | O_CLOEXEC, 0600);
		if (fd < 0) {
			rc = 7;
			goto out;
		}
		spool_open = 1;
		rc = copy_cipher(input_fd, fd, item->bytes);
		if (rc || fsync(fd) || lseek(fd, 0, SEEK_SET) < 0) {
			if (!rc)
				rc = 7;
			goto out;
		}
	}
	if (!sealed && !ready) {
		if (fstatat(l.dir, tree, &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
			rc = 7;
			goto out;
		}
		stage_safe = 1;
	}
	rc = extract(fd, &r, (sealed || ready) ? -1 : l.dir, tree);
	if (rc)
		goto out;
	if (memcmp(r.digest, item->digest, 32) || (same && memcmp(r.digest, old.digest, 32))) {
		rc = 6;
		goto out;
	}
	if (timed_out(item->expires)) {
		rc = 5;
		goto out;
	}
	if (!require_existing && same) {
		if (renameat(l.dir, spool, l.dir, obj) || fsync(l.dir)) {
			rc = 7;
			goto out;
		}
		spool_open = 0;
	} else if (!require_existing) {
		if (linkat(l.dir, spool, l.dir, obj, 0)) {
			rc = errno == EEXIST ? 6 : 7;
			goto out;
		}
		linked = 1;
	}
	if (!sealed) {
		rc = guard(item->path, item->kind, data);
		if (rc)
			goto out;
		guard_held = 1;
		root = open(c->root, DIRFLAGS);
		if (root < 0 || (parent = parent_at(root, item->path, 1, leaf)) < 0) {
			rc = 3;
			goto out;
		}
		has = fstatat(parent, leaf, &st, AT_SYMLINK_NOFOLLOW) == 0;
		if (ready && !has) {
			rc = 3;
			goto out;
		}
		if (!has && errno != ENOENT) {
			rc = 7;
			goto out;
		}
		if (has) {
			if (!found || !old.has_applied) {
				rc = 3;
				goto out;
			}
			rc = current_matches(parent, leaf, &old, old.applied);
			if (rc)
				goto out;
		}
		if (timed_out(r.item.expires)) {
			rc = 5;
			goto out;
		}
		if (!has || memcmp(old.applied, r.digest, 32)) {
			rc = put_named(&l, &r, 'j');
			if (rc)
				goto out;
			journaled = 1;
			if (move_private(l.dir, tree, l.dir, pending, 0)) {
				rc = 7;
				goto out;
			}
			stage_safe = 0;
			if (fsync(l.dir)) {
				rc = 7;
				goto out;
			}
			if (move_private(l.dir, pending, parent, leaf, has)) {
				rc = errno == EEXIST ? 3 : 7;
				goto out;
			}
			if (has) {
				/* Competing replacement between validation and atomic exchange.
				 * Preserve the demoted data until it has been checked again. */
				stage_safe = 0;
				rc = current_matches(l.dir, pending, &old, old.applied);
				if (rc) {
					(void)move_private(l.dir, pending, parent, leaf, 1);
					goto out;
				}
				swapped = 1;
			}
			if (fsync(parent) || fsync(l.dir)) {
				rc = 7;
				goto out;
			}
		}
		memcpy(r.applied, r.digest, 32);
		r.has_applied = 1;
	}
	if (require_existing && (sealed || ready)) {
		rc = 0;
		goto out;
	}
	writing_record = 1;
	rc = put_record(&l, &r);
	if (!rc) {
		if (swapped)
			rc = remove_tree(l.dir, pending, 0);
		if (!rc && journaled && (unlinkat(l.dir, journal, 0) || fsync(l.dir)))
			rc = 7;
		if (found && !same) {
			objname(oldobj, 'v', old.item.version);
			if (unlinkat(l.dir, oldobj, 0) && errno != ENOENT)
				rc = 7;
		}
	}
out:
	if (guard_held && c->transfer && c->transfer->release_guard)
		c->transfer->release_guard(data);
	if (stage_safe && tree[0] && remove_tree(l.dir, tree, 0) && !rc)
		rc = 7;
	if (linked && !writing_record && !journaled)
		unlinkat(l.dir, obj, 0);
	if (spool_open)
		unlinkat(l.dir, spool, 0);
	if (fd >= 0)
		close(fd);
	if (parent >= 0)
		close(parent);
	if (root >= 0)
		close(root);
	leave(&l);
	xf_wipe(&old, sizeof(old));
	xf_wipe(&r, sizeof(r));
	return rc;
}
/* A journal records the fully verified candidate with the pre-exchange
 * applied digest. Recovery only finishes metadata and staging cleanup. It
 * never writes new bytes into a worktree or overwrites a concurrent edit. */
static int recover_one(struct locked *l, const char *journal)
{
	struct record r;
	char pending[36], leaf[256];
	struct stat st;
	unsigned char work_hash[32], stage_hash[32];
	int rc, root = -1, parent = -1, has_work = 0, has_stage = 0, new_work = 0;
	char kind;
	uint64_t bytes;
	rc = get_record(l, journal, &r);
	if (rc)
		return rc;
	objname(pending, 'p', r.item.share);
	root = open(l->ctx->root, DIRFLAGS);
	if (root < 0) {
		rc = 7;
		goto out;
	}
	parent = parent_at(root, r.item.path, 0, leaf);
	if (parent < 0 && errno != ENOENT) {
		rc = 3;
		goto out;
	}
	if (parent >= 0) {
		has_work = !fstatat(parent, leaf, &st, AT_SYMLINK_NOFOLLOW);
		if (!has_work && errno != ENOENT) {
			rc = 7;
			goto out;
		}
	}
	if (has_work) {
		rc = snapshot(parent, leaf, &r, -1, work_hash, &kind, &bytes);
		if (rc)
			goto out;
		new_work = !memcmp(work_hash, r.digest, 32);
		if (!new_work && (!r.has_applied || memcmp(work_hash, r.applied, 32))) {
			rc = 3;
			goto out;
		}
	}
	has_stage = !fstatat(l->dir, pending, &st, AT_SYMLINK_NOFOLLOW);
	if (!has_stage && errno != ENOENT) {
		rc = 7;
		goto out;
	}
	if (has_stage) {
		rc = snapshot(l->dir, pending, &r, -1, stage_hash, &kind, &bytes);
		if (rc)
			goto out;
		if (memcmp(stage_hash, r.digest, 32) && (!r.has_applied || memcmp(stage_hash, r.applied, 32))) {
			rc = 3;
			goto out;
		}
		/* The only prior working copy might now be in staging. Preserve it. */
		if (!has_work && r.has_applied && !memcmp(stage_hash, r.applied, 32)) {
			rc = 3;
			goto out;
		}
	}
	if (new_work) {
		memcpy(r.applied, r.digest, 32);
		r.has_applied = 1;
		rc = put_record(l, &r);
		if (rc)
			goto out;
	}
	if (has_stage) {
		rc = remove_tree(l->dir, pending, 0);
		if (rc)
			goto out;
	}
	if (unlinkat(l->dir, journal, 0) || fsync(l->dir))
		rc = 7;
out:
	if (parent >= 0)
		close(parent);
	if (root >= 0)
		close(root);
	xf_wipe(&r, sizeof(r));
	return rc;
}
static int recover_pending(struct locked *l)
{
	DIR *d;
	struct dirent *e;
	int fd = openat(l->dir, ".", DIRFLAGS), rc = 0;
	if (fd < 0)
		return 7;
	d = fdopendir(fd);
	if (!d) {
		close(fd);
		return 7;
	}
	for (;;) {
		errno = 0;
		e = readdir(d);
		if (!e) {
			if (errno)
				rc = 7;
			break;
		}
		if (valid_name(e->d_name, 'j')) {
			rc = recover_one(l, e->d_name);
			if (rc)
				break;
		}
	}
	closedir(d);
	return rc;
}
struct refs {
	unsigned char (*v)[16];
	size_t n, cap;
};
static int ref_record(struct locked *l, const char *name, struct record *r, void *arg)
{
	struct refs *refs = arg;
	(void)l;
	(void)name;
	if (timed_out(r->item.expires))
		return 0;
	if (refs->n == refs->cap) {
		void *p;
		size_t next = refs->cap ? refs->cap * 2 : 16;
		if (next < refs->cap || next > SIZE_MAX / 16)
			return 7;
		p = realloc(refs->v, next * 16);
		if (!p)
			return 7;
		refs->v = p;
		refs->cap = next;
	}
	memcpy(refs->v[refs->n++], r->item.version, 16);
	return 0;
}
static int id_cmp(const void *a, const void *b)
{
	return memcmp(a, b, 16);
}
static int expire_blob(struct locked *l, const char *unused, struct record *r, void *arg)
{
	struct refs *refs = arg;
	char obj[36];
	struct stat st;
	unsigned char absent[32] = { 0 };
	int rc, removed;
	(void)unused;
	if (!timed_out(r->item.expires) ||
	    (refs->n && bsearch(r->item.version, refs->v, refs->n, 16, id_cmp)))
		return 0;
	objname(obj, 'v', r->item.version);
	if (fstatat(l->dir, obj, &st, AT_SYMLINK_NOFOLLOW))
		return errno == ENOENT ? 0 : 7;
	rc = audit_begin(l, r, "expire-gc", 'G', XV_AUDIT_REMOVED, absent);
	if (rc)
		return rc;
	removed = unlinkat(l->dir, obj, 0) || fsync(l->dir);
	rc = audit_replay(l);
	return rc ? rc : (removed ? 7 : 0);
}
int xv_gc(const struct xv_ctx *c)
{
	struct locked l;
	struct refs refs = { NULL, 0, 0 };
	DIR *d = NULL;
	struct dirent *e;
	int fd, rc = enter(&l, c, 1);
	if (rc)
		return rc;
	rc = records(&l, ref_record, &refs);
	if (rc)
		goto out;
	if (refs.n)
		qsort(refs.v, refs.n, 16, id_cmp);
	rc = records(&l, expire_blob, &refs);
	if (rc)
		goto out;
	fd = openat(l.dir, ".", DIRFLAGS);
	if (fd < 0) {
		rc = 7;
		goto out;
	}
	d = fdopendir(fd);
	if (!d) {
		close(fd);
		rc = 7;
		goto out;
	}
	for (;;) {
		const char *name;
		errno = 0;
		e = readdir(d);
		if (!e) {
			if (errno)
				rc = 7;
			break;
		}
		name = e->d_name;
		if (valid_name(name, 'v')) {
			unsigned i;
			unsigned char id[16];
			for (i = 0; i < 16; i++) {
				unsigned char a = name[2 + i * 2], b = name[3 + i * 2];
				id[i] = (unsigned char)(((a <= '9' ? a - '0' : a - 'a' + 10) << 4) | (b <= '9' ? b - '0' : b - 'a' + 10));
			}
			if (refs.n && bsearch(id, refs.v, refs.n, 16, id_cmp))
				continue;
		} else if (!valid_name(name, 't') && !valid_name(name, 's'))
			continue;
		rc = remove_tree(l.dir, name, 0);
		if (rc)
			break;
	}
	if (!rc && fsync(l.dir))
		rc = 7;
out:
	if (d)
		closedir(d);
	free(refs.v);
	leave(&l);
	return rc;
}
int xv_permit(const struct xv_ctx *c, const unsigned char delegate[32], const unsigned char recipient[32],
	      const unsigned char share[16], const unsigned char version[16], uint64_t epoch, uint64_t *expires)
{
	struct locked l;
	struct record r;
	int rc = enter(&l, c, 0);
	if (rc)
		return rc;
	rc = authorize(&l, recipient, share, version, epoch, &r);
	if (!rc && (!visible(c, &r, delegate) || !key_in((const unsigned char(*)[32])r.via, r.nvia, delegate)))
		rc = 5;
	if (!rc)
		*expires = r.item.expires;
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
int xv_cached(const struct xv_ctx *c, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, int *fd, unsigned char key[32])
{
	struct locked l;
	struct record r;
	char name[36];
	struct stat st;
	int rc = enter(&l, c, 0);
	if (rc)
		return rc;
	*fd = -1;
	objname(name, 'm', share);
	rc = get_record(&l, name, &r);
	if (!rc && (!r.item.received || timed_out(r.item.expires) || memcmp(r.owner, owner, 32) ||
		    memcmp(r.item.version, version, 16) || r.item.epoch != epoch))
		rc = 5;
	if (!rc) {
		objname(name, 'v', version);
		*fd = openat(l.dir, name, FILEFLAGS);
		if (*fd < 0 || fstat(*fd, &st) || !S_ISREG(st.st_mode)) {
			if (*fd >= 0)
				close(*fd);
			*fd = -1;
			rc = 7;
		} else if (key)
			memcpy(key, r.key, 32);
	}
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}

int xv_receive(const struct xv_ctx *c, const unsigned char owner[32], const struct xv_item *i,
	       const unsigned char key[32], int input_fd, int sealed, xv_guard guard, void *data)
{
	return receive_impl(c, owner, i, key, input_fd, sealed, guard, data, 0);
}
int xv_apply_cached(const struct xv_ctx *c, const struct xv_item *i, int sealed,
		    xv_guard guard, void *data)
{
	if (!i)
		return 5;
	return receive_impl(c, i->owner, i, NULL, -1, sealed, guard, data, 1);
}

int xv_restore_mode(const struct xv_ctx *c, const struct xv_item *i, int sealed, xv_guard guard, void *data)
{
	return i && i->received ? xv_apply_cached(c, i, sealed, guard, data) : 5;
}

/* A complete, authenticated publisher inventory can invalidate a formerly
 * received version. Keep the user's working files and Git exclusion intact. */
int xv_forget(const struct xv_ctx *c, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch)
{
	struct locked l;
	struct record r;
	char name[36];
	int rc = enter(&l, c, 1);
	if (rc)
		return rc;
	objname(name, 'm', share);
	rc = get_record(&l, name, &r);
	if (!rc && r.item.received && !memcmp(owner, r.owner, 32) &&
	    !memcmp(version, r.item.version, 16) && r.item.epoch == epoch)
		rc = erase_as(&l, name, &r, NULL, "owner-withdrawal");
	if (rc == 5)
		rc = 0;
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}

int xv_digest(const struct xv_ctx *c, const unsigned char recipient[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, unsigned char digest[32])
{
	struct locked l;
	struct record r;
	int rc = enter(&l, c, 0);
	if (rc)
		return rc;
	rc = authorize(&l, recipient, share, version, epoch, &r);
	if (!rc)
		memcpy(digest, r.digest, 32);
	leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}

int xv_restore(const struct xv_ctx *c, const struct xv_item *i, xv_guard guard, void *data)
{
	return xv_restore_mode(c, i, 0, guard, data);
}
