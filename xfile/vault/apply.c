/* SPDX-License-Identifier: GPL-2.0-only */
/* Authenticated reception and same-filesystem worktree transactions. */
#include "xfile/core/posix-dir.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/protect/validate.h"
#include "xfile/vault/transaction-internal.h"
#ifdef __linux__
# include <sys/syscall.h>
#endif
#ifdef __APPLE__
# include <sys/attr.h>
#endif

/* Atomic exchange requires matching volumes. Check the closest existing
 * parent, including mounts below the checkout, before requesting the body. */
int xv_can_apply(const struct xv_ctx *c, const char *path)
{
	struct stat store, dest;
	char buf[XV_PATH], *p, *next;
	int fd, rc = 0;
	if (!xfile_path_ok(path) || stat(c->storage->path, &store))
		return 7;
	fd = open(c->storage->root, DIRFLAGS);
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

/* Only deletes private staging data or a previously verified demoted version. */
int xv_remove_tree(int parent, const char *name, unsigned depth)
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
		rc = xv_remove_tree(fd, e->d_name, depth + 1);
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
		if (write_in_full(out, buf, (size_t)n) < 0)
			return 7;
	}
}

static int current_matches(int parent, const char *leaf, struct record *r, const unsigned char want[32])
{
	unsigned char hash[32];
	char kind;
	uint64_t bytes;
	int rc = xv_snapshot(parent, leaf, r, -1, hash, &kind, &bytes);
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
	    !xfile_path_ok(item->path) || item->bytes > XV_MAX_TREE || !item->epoch ||
	    (item->kind != 'f' && item->kind != 'd') || (!sealed && !guard))
		return 2;
	if (xv_timed_out(item->expires))
		return 5;
	rc = xv_enter(&l, c, 1);
	if (rc)
		return rc;
	if (c->transfer) {
		unsigned char generation[16];
		rc = xv_transfer_generation(&l, generation, 0);
		if (!rc && memcmp(generation, c->transfer->generation, 16))
			rc = 5;
		if (rc)
			goto out;
	}
	rc = xv_lookup(&l, item->path, &old, &found);
	if (rc)
		goto out;
	xv_objname(meta, 'm', item->share);
	if (require_existing && (!found || !old.item.received || old.item.epoch != item->epoch ||
				 memcmp(old.item.version, item->version, 16) || old.item.bytes != item->bytes ||
				 old.item.kind != item->kind || old.item.expires != item->expires ||
				 memcmp(old.owner, owner, 32) || memcmp(old.item.share, item->share, 16) ||
				 xv_timed_out(old.item.expires))) {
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
		if ((old.item.epoch == item->epoch &&
		     (!same || item->expires != old.item.expires)) ||
		    (same && (item->bytes != old.item.bytes ||
			      item->kind != old.item.kind ||
			      memcmp(item->digest, old.digest, 32) ||
			      (key && memcmp(key, old.key, 32))))) {
			rc = 6;
			goto out;
		}
		r = old;
	} else {
		rc = xv_get_record(&l, meta, &existing);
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
	xv_objname(obj, 'v', item->version);
	xv_objname(pending, 'p', item->share);
	xv_objname(journal, 'j', item->share);
	if (xv_new_name(spool, 't') || xv_new_name(tree, 's')) {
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
			int wt = open(c->storage->root, DIRFLAGS);
			int dir = wt < 0 ? -1 : xv_parent_at(wt, item->path, 0, leaf);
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
	rc = xv_extract(fd, &r, (sealed || ready) ? -1 : l.dir, tree);
	if (rc)
		goto out;
	if (memcmp(r.digest, item->digest, 32) || (same && memcmp(r.digest, old.digest, 32))) {
		rc = 6;
		goto out;
	}
	if (xv_timed_out(item->expires)) {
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
		root = open(c->storage->root, DIRFLAGS);
		if (root < 0 || (parent = xv_parent_at(root, item->path, 1, leaf)) < 0) {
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
		if (xv_timed_out(r.item.expires)) {
			rc = 5;
			goto out;
		}
		if (!has || memcmp(old.applied, r.digest, 32)) {
			rc = xv_put_named(&l, &r, 'j');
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
	rc = xv_put_record(&l, &r);
	if (!rc) {
		if (swapped)
			rc = xv_remove_tree(l.dir, pending, 0);
		if (!rc && journaled && (unlinkat(l.dir, journal, 0) || fsync(l.dir)))
			rc = 7;
		if (found && !same) {
			xv_objname(oldobj, 'v', old.item.version);
			if (unlinkat(l.dir, oldobj, 0) && errno != ENOENT)
				rc = 7;
		}
	}
out:
	if (guard_held && c->transfer && c->transfer->release_guard)
		c->transfer->release_guard(data);
	if (stage_safe && tree[0] && xv_remove_tree(l.dir, tree, 0) && !rc)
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
	xv_leave(&l);
	xf_wipe(&old, sizeof(old));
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
