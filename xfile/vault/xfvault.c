/* SPDX-License-Identifier: GPL-2.0-only */
/* Per-worktree encrypted item store. All record and object names are random
 * identifiers. Private metadata is authenticated under the caller's wrap key. */
#include "xfile/core/posix-dir.h"
#include "wrapper.h"
#include "xfile/protect/validate.h"
#include "xfile/core/item.h"
#include "xfile/vault/transaction-internal.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/protect/xfunicode.h"
#include "xfile/vault/xfaudit.h"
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

void xv_store_close(struct xv_store *store)
{
	if (!store)
		return;
	xf_wipe(store->wrap, sizeof(store->wrap));
	free(store);
}

int xv_store_open(struct xv_store **out, const char *path, const char *root,
		  int (*unlock)(unsigned char key[32]))
{
	struct xv_store *store;
	int rc;

	*out = NULL;
	store = calloc(1, sizeof(*store));
	if (!store)
		return 7;
	rc = unlock(store->wrap);
	if (rc) {
		xv_store_close(store);
		return rc;
	}
	store->path = path;
	store->root = root;
	*out = store;
	return 0;
}

const char *xv_store_path(const struct xv_ctx *ctx)
{
	return ctx->storage->path;
}

int xv_matches_root(const struct xv_ctx *ctx, const char *root)
{
	return !strcmp(ctx->storage->root, root);
}

#define XV_META		(XV_PATH + XV_ACL * 64 + 256)

void xv_objname(char name[36], char type, const unsigned char id[16])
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
int xv_new_name(char name[36], char type)
{
	unsigned char id[16];
	if (xf_random(id, sizeof(id)))
		return -1;
	xv_objname(name, type, id);
	return 0;
}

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
int xv_parent_at(int root, const char *path, int create, char leaf[256])
{
	char tmp[XV_PATH], *p, *slash;
	int cur = openat(root, ".", DIRFLAGS);
	if (!xfile_path_ok(path) || cur < 0) {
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
int xv_enter(struct locked *l, const struct xv_ctx *c, int write_lock)
{
	struct stat st;
	l->ctx = c;
	l->lock = -1;
	l->dir = open(c->storage->path, DIRFLAGS);
	if (l->dir < 0)
		return 7;
	if (fstat(l->dir, &st) || st.st_uid != geteuid() || (st.st_mode & 077))
		goto fail;
	l->lock = openat(l->dir, "lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (l->lock < 0 || fstat(l->lock, &st) || !S_ISREG(st.st_mode) ||
	    st.st_uid != geteuid() || st.st_nlink != 1 || (st.st_mode & 077))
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
		int rc = xv_audit_replay(l);
		if (!rc)
			rc = xv_recover_pending(l);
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
void xv_leave(struct locked *l)
{
	close(l->lock);
	close(l->dir);
}
/* Withdrawal invalidates work already in flight. The existing lock inode is
 * stable across processes. Empty legacy locks have all-zero generation. */
int xv_transfer_generation(struct locked *l, unsigned char out[16], int renew)
{
	ssize_t n;
	if (lseek(l->lock, 0, SEEK_SET) < 0)
		return 7;
	if (renew)
		return xf_random(out, 16) || write_in_full(l->lock, out, 16) < 0 || fsync(l->lock) ? 7 : 0;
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
	int rc = xv_enter(&l, ctx, 0);
	if (!rc) {
		rc = xv_transfer_generation(&l, transfer->generation, 0);
		xv_leave(&l);
	}
	if (!rc)
		ctx->transfer = transfer;
	return rc;
}

int xv_timed_out(uint64_t expires)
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
	put_be64(p, r->item.epoch);
	p += 8;
	put_be64(p, r->item.expires);
	p += 8;
	put_be64(p, r->item.bytes);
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
	r->item.epoch = get_be64(p);
	p += 8;
	r->item.expires = get_be64(p);
	p += 8;
	r->item.bytes = get_be64(p);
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
	    !xfile_stored_path_ok((const char *)p))
		return 6;
	memcpy(r->item.path, p, (size_t)(end - p));
	return 0;
}
static int meta_key(const struct locked *l, const unsigned char salt[32], unsigned char out[32])
{
	const char label[] = "Git XFile private item metadata v1";
	return xf_hkdf(salt, 32, l->ctx->storage->wrap, 32, label, sizeof(label) - 1, out, 32);
}
int xv_put_named(struct locked *l, const struct record *r, char type)
{
	char tmp[36], name[36];
	unsigned char buf[XV_META], salt[32], key[32], tag[16], nonce[12] = { 0 };
	size_t n = encode_record(r, buf);
	int fd = -1, rc = 7;
	xv_objname(name, type, r->item.share);
	if (xv_new_name(tmp, 't') || xf_random(salt, 32) || meta_key(l, salt, key) ||
	    xf_seal(key, nonce, name, 34, buf, n, buf, tag))
		goto out;
	fd = openat(l->dir, tmp, O_EXCL | O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		goto out;
	if (write_in_full(fd, salt, 32) >= 0 && write_in_full(fd, buf, n) >= 0 &&
	    write_in_full(fd, tag, 16) >= 0 &&
	    !fsync(fd) && !renameat(l->dir, tmp, l->dir, name))
		rc = fsync(l->dir) ? 7 : 0;
	close(fd);
	unlinkat(l->dir, tmp, 0);
out:
	xf_wipe(key, sizeof(key));
	xf_wipe(buf, sizeof(buf));
	return rc;
}
int xv_get_record(struct locked *l, const char *name, struct record *r)
{
	unsigned char buf[XV_META], salt[32], key[32], tag[16], nonce[12] = { 0 };
	struct stat st;
	int fd = openat(l->dir, name, FILEFLAGS), rc = 6;
	if (fd < 0)
		return errno == ENOENT ? 5 : 7;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
	    st.st_nlink != 1 || (st.st_mode & 077) ||
	    st.st_size < 48 || st.st_size > (off_t)(sizeof(buf) + 48))
		goto out;
	{
		size_t n = (size_t)st.st_size - 48;
		if (read_in_full(fd, salt, 32) != 32 || read_in_full(fd, buf, n) != (ssize_t)n || read_in_full(fd, tag, 16) != 16 ||
		    !xv_at_eof(fd) || meta_key(l, salt, key) || xf_open(key, nonce, name, 34, buf, n, tag, buf))
			goto out;
		rc = decode_record(r, buf, n);
		if (!rc) {
			char actual[36];
			xv_objname(actual, *name, r->item.share);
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
		xv_objname(name, 'v', event->version);
		*present = !fstatat(l->dir, name, &st, AT_SYMLINK_NOFOLLOW);
		return *present || errno == ENOENT ? 0 : 7;
	} else {
		struct record r;
		int rc;
		xv_objname(name, 'm', event->share);
		rc = xv_get_record(l, name, &r);
		*present = !rc;
		if (!rc)
			record_digest(&r, digest);
		xf_wipe(&r, sizeof(r));
		return rc == 5 ? 0 : rc;
	}
}
int xv_audit_replay(struct locked *l)
{
	return xfa_recover(l->dir, l->ctx->storage->wrap, audit_probe, l);
}
int xv_audit_begin(struct locked *l, const struct record *r, const char *operation,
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
	rc = xfa_prepare(l->dir, l->ctx->storage->wrap, mode, desired, &e);
	xf_wipe(&e, sizeof(e));
	return rc;
}
int xv_put_record(struct locked *l, const struct record *r)
{
	struct record old;
	char name[36];
	unsigned char desired[32], before[32];
	unsigned changes = 0;
	int rc, exists;
	const char *operation;
	xv_objname(name, 'm', r->item.share);
	rc = xv_get_record(l, name, &old);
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
	rc = xv_audit_begin(l, r, operation, 'M', changes, desired);
	if (!rc) {
		int mutated = xv_put_named(l, r, 'm');
		rc = xv_audit_replay(l);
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
	int rc = xv_enter(&l, c, 1);
	if (!rc) {
		rc = xfa_read(l.dir, c->storage->wrap, fn, arg);
		xv_leave(&l);
	}
	return rc;
}

int xv_valid_name(const char *s, char type)
{
	return strlen(s) == 34 && s[0] == type && s[1] == '-' && strspn(s + 2, "0123456789abcdef") == 32;
}
int xv_records(struct locked *l, walk_record fn, void *arg)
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
		if (!xv_valid_name(e->d_name, 'm'))
			continue;
		rc = xv_get_record(l, e->d_name, &r);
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
	if (r->item.received || xv_timed_out(r->item.expires))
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
	/* A local listing may be the first command after an interrupted
	 * materialization. Complete recovery before reporting its state. */
	int rc = xv_enter(&l, c, !peer && !default_only);
	if (rc)
		return rc;
	rc = xv_records(&l, list_record, &a);
	xv_leave(&l);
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
	rc = xv_enter(&l, c, 0);
	if (rc)
		return rc;
	for (i = 0; i < nr; i++) {
		const struct xv_item *expected = &items[i];
		char name[36];
		xv_objname(name, 'm', expected->share);
		rc = xv_get_record(&l, name, &r);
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
	if (!rc && xv_timed_out(earliest))
		rc = 3;
	xf_wipe(&r, sizeof(r));
	xv_leave(&l);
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
int xv_lookup(struct locked *l, const char *path, struct record *r, int *found)
{
	struct lookup a = { path, r, 0, 0 };
	int rc = xv_records(l, lookup_record, &a);
	*found = a.found;
	return rc ? rc : (a.overlap ? 3 : 0);
}

int xv_if_unused(const struct xv_ctx *ctx, const char *path,
		 int (*action)(const char *, void *), void *data)
{
	struct locked l;
	struct record record;
	int found, rc = xv_enter(&l, ctx, 1);

	if (rc)
		return rc;
	rc = xv_lookup(&l, path, &record, &found);
	xf_wipe(&record, sizeof(record));
	if (!rc)
		rc = found ? 3 : action(path, data);
	xv_leave(&l);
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
	QSORT(a, n, key_cmp);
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
	int rc = xfa_open_blob(l->dir, l->ctx->storage->wrap, PAIR_INTENT,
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
		uint64_t epoch = get_be64(row + 32);
		char file[36];
		xv_objname(file, 'm', row);
		rc = xv_get_record(l, file, &r);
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
		rc = xv_put_record(l, &r);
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
	rc = xv_enter(&l, ctx, 1);
	if (rc)
		return rc;
	memcpy(intent, "XPG1", 4);
	memcpy(intent + 4, pub, 32);
	for (i = 0; i < count; i++) {
		const struct xv_item *offer = &offers[i];
		char name[36];
		size_t j;
		xv_objname(name, 'm', offer->share);
		rc = xv_get_record(&l, name, &r);
		if (rc)
			goto out;
		if (r.item.kind != 'd' || r.item.received || xv_timed_out(r.item.expires) ||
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
		put_be64(intent + size + 32, offer->epoch);
		size += PAIR_ENTRY;
	}
	if (size != PAIR_HEADER) {
		rc = xfa_save_blob(l.dir, ctx->storage->wrap, PAIR_INTENT, intent, size);
		if (!rc)
			rc = recover_pair(&l);
	}
out:
	xv_leave(&l);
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
	if (!xfile_path_ok(path) || n > XV_ACL || (n && !acl) || nvia > XV_ACL || (nvia && !via))
		return 2;
	rc = xv_enter(&l, c, 1);
	if (rc)
		return rc;
	rc = xv_lookup(&l, path, &old, &found);
	if (rc)
		goto out;
	if (found && old.item.received) {
		rc = 3;
		goto out;
	}
	root = open(c->storage->root, DIRFLAGS);
	if (root < 0 || (parent = xv_parent_at(root, path, 0, leaf)) < 0) {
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
		xv_objname(m, 'm', r.item.share);
		rc = xv_get_record(&l, m, &check);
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
		xv_objname(obj, 'v', r.item.version);
		fd = openat(l.dir, obj, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
		if (fd < 0)
			goto out;
		created = 1;
	}
	rc = xv_snapshot(parent, leaf, &r, fd, r.digest, &r.item.kind, &r.item.bytes);
	if (rc || dry_run)
		goto out;
	rc = xv_snapshot(parent, leaf, &r, -1, second, &kind, &bytes);
	if (rc || memcmp(second, r.digest, 32) || kind != r.item.kind || bytes != r.item.bytes) {
		if (!rc)
			rc = 3;
		goto out;
	}
	if (found && !xv_timed_out(old.item.expires) && !memcmp(old.digest, r.digest, 32)) {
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
	rc = xv_put_record(&l, &r);
	/* On directory fsync failure a rename may already be visible. Keep the
	 * new object in that ambiguous case rather than orphaning a live record. */
	committed = !found || memcmp(old.item.version, r.item.version, 16);
	if (!rc && found && committed) {
		xv_objname(oldobj, 'v', old.item.version);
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
	xv_leave(&l);
	xf_wipe(&r, sizeof(r));
	xf_wipe(&old, sizeof(old));
	return rc;
}
static int erase_as(struct locked *l, const char *name, struct record *r, struct xv_summary *summary, const char *operation)
{
	char obj[36];
	unsigned char absent[32] = { 0 };
	int deleted, rc = xv_audit_begin(l, r, operation, 'D', XV_AUDIT_REMOVED, absent);
	if (rc)
		return rc;
	xv_objname(obj, 'v', r->item.version);
	deleted = unlinkat(l->dir, name, 0) || fsync(l->dir);
	rc = xv_audit_replay(l);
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
	if (!xfile_stored_path_ok(path))
		return 2;
	rc = xv_enter(&l, c, 1);
	if (rc)
		return rc;
	{
		unsigned char generation[16];
		rc = xv_transfer_generation(&l, generation, 1);
	}
	if (!rc)
		rc = xv_lookup(&l, path, &r, &found);
	if (!rc && found) {
		xv_objname(name, 'm', r.item.share);
		rc = erase_record(&l, name, &r, summary);
	}
	xv_leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
int xv_clean_report(const struct xv_ctx *c, struct xv_summary *summary)
{
	struct locked l;
	int rc = xv_enter(&l, c, 1);
	if (rc)
		return rc;
	{
		unsigned char generation[16];
		rc = xv_transfer_generation(&l, generation, 1);
	}
	if (!rc)
		rc = xv_records(&l, erase_record, summary);
	xv_leave(&l);
	return rc;
}
static int authorize(struct locked *l, const unsigned char peer[32], const unsigned char share[16],
		     const unsigned char version[16], uint64_t epoch, struct record *r)
{
	char name[36];
	int rc;
	if (!peer)
		return 5;
	xv_objname(name, 'm', share);
	rc = xv_get_record(l, name, r);
	if (rc)
		return rc;
	return visible(l->ctx, r, peer) && !memcmp(version, r->item.version, 16) && epoch == r->item.epoch ? 0 : 5;
}
int xv_allowed(const struct xv_ctx *c, const unsigned char peer[32], const unsigned char share[16],
	       const unsigned char version[16], uint64_t epoch)
{
	struct locked l;
	struct record r;
	int rc = xv_enter(&l, c, 0);
	if (rc)
		return rc;
	rc = authorize(&l, peer, share, version, epoch, &r);
	xv_leave(&l);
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
	int rc = xv_enter(&l, c, 0);
	if (rc)
		return rc;
	*fd = -1;
	rc = authorize(&l, peer, share, version, epoch, &r);
	if (!rc) {
		xv_objname(obj, 'v', version);
		*fd = openat(l.dir, obj, FILEFLAGS);
		if (*fd < 0 || fstat(*fd, &st) || !S_ISREG(st.st_mode)) {
			if (*fd >= 0)
				close(*fd);
			*fd = -1;
			rc = 7;
		} else
			memcpy(key, r.key, 32);
	}
	xv_leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
int xv_permit(const struct xv_ctx *c, const unsigned char delegate[32], const unsigned char recipient[32],
	      const unsigned char share[16], const unsigned char version[16], uint64_t epoch, uint64_t *expires)
{
	struct locked l;
	struct record r;
	int rc = xv_enter(&l, c, 0);
	if (rc)
		return rc;
	rc = authorize(&l, recipient, share, version, epoch, &r);
	if (!rc && (!visible(c, &r, delegate) || !key_in((const unsigned char(*)[32])r.via, r.nvia, delegate)))
		rc = 5;
	if (!rc)
		*expires = r.item.expires;
	xv_leave(&l);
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
	int rc = xv_enter(&l, c, 0);
	if (rc)
		return rc;
	*fd = -1;
	xv_objname(name, 'm', share);
	rc = xv_get_record(&l, name, &r);
	if (!rc && (!r.item.received || xv_timed_out(r.item.expires) || memcmp(r.owner, owner, 32) ||
		    memcmp(r.item.version, version, 16) || r.item.epoch != epoch))
		rc = 5;
	if (!rc) {
		xv_objname(name, 'v', version);
		*fd = openat(l.dir, name, FILEFLAGS);
		if (*fd < 0 || fstat(*fd, &st) || !S_ISREG(st.st_mode)) {
			if (*fd >= 0)
				close(*fd);
			*fd = -1;
			rc = 7;
		} else if (key)
			memcpy(key, r.key, 32);
	}
	xv_leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}

/* A complete, authenticated publisher inventory can invalidate a formerly
 * received version. Keep the user's working files and Git exclusion intact. */
int xv_forget(const struct xv_ctx *c, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch)
{
	struct locked l;
	struct record r;
	char name[36];
	int rc = xv_enter(&l, c, 1);
	if (rc)
		return rc;
	xv_objname(name, 'm', share);
	rc = xv_get_record(&l, name, &r);
	if (!rc && r.item.received && !memcmp(owner, r.owner, 32) &&
	    !memcmp(version, r.item.version, 16) && r.item.epoch == epoch)
		rc = erase_as(&l, name, &r, NULL, "owner-withdrawal");
	if (rc == 5)
		rc = 0;
	xv_leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}

int xv_digest(const struct xv_ctx *c, const unsigned char recipient[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, unsigned char digest[32])
{
	struct locked l;
	struct record r;
	int rc = xv_enter(&l, c, 0);
	if (rc)
		return rc;
	rc = authorize(&l, recipient, share, version, epoch, &r);
	if (!rc)
		memcpy(digest, r.digest, 32);
	xv_leave(&l);
	xf_wipe(&r, sizeof(r));
	return rc;
}
