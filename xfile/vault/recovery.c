/* SPDX-License-Identifier: GPL-2.0-only */
#include "xfile/core/posix-dir.h"
#include "xfile/vault/transaction-internal.h"
#include "xfile/crypto/xfcrypto.h"

/*
 * The live record may be the predecessor or the already committed
 * revision. A stale journal must never roll back a newer subscription
 * or replace a local publication, even when the worktree bytes match.
 */
static int check_intent(struct locked *l, const struct record *intent)
{
	struct record live;
	char name[36];
	int rc;

	if (!intent->item.received || !intent->item.epoch ||
	    intent->n || intent->nvia)
		return 6;
	xv_objname(name, 'm', intent->item.share);
	rc = xv_get_record(l, name, &live);
	if (rc == 5)
		return intent->has_applied ? 3 : 0;
	if (!rc && (!live.item.received ||
		    strcmp(live.item.path, intent->item.path) ||
		    memcmp(live.owner, intent->owner, sizeof(live.owner)) ||
		    live.item.epoch > intent->item.epoch))
		rc = 3;
	if (!rc && live.item.epoch == intent->item.epoch &&
	    (memcmp(live.item.version, intent->item.version, 16) ||
	     memcmp(live.digest, intent->digest, 32) ||
	     memcmp(live.key, intent->key, 32) ||
	     live.item.kind != intent->item.kind ||
	     live.item.bytes != intent->item.bytes ||
	     live.item.expires != intent->item.expires))
		rc = 6;
	xf_wipe(&live, sizeof(live));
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
	rc = xv_get_record(l, journal, &r);
	if (!rc)
		rc = check_intent(l, &r);
	if (rc)
		goto out;
	xv_objname(pending, 'p', r.item.share);
	root = open(l->ctx->storage->root, DIRFLAGS);
	if (root < 0) {
		rc = 7;
		goto out;
	}
	parent = xv_parent_at(root, r.item.path, 0, leaf);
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
		rc = xv_snapshot(parent, leaf, &r, -1, work_hash, &kind, &bytes);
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
		rc = xv_snapshot(l->dir, pending, &r, -1, stage_hash, &kind, &bytes);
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
		/* The previous process may have died immediately after rename. */
		if (fsync(parent) || fsync(l->dir)) {
			rc = 7;
			goto out;
		}
		memcpy(r.applied, r.digest, 32);
		r.has_applied = 1;
		rc = xv_put_record(l, &r);
		if (rc)
			goto out;
	}
	if (has_stage) {
		rc = xv_remove_tree(l->dir, pending, 0);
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

int xv_recover_pending(struct locked *l)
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
		if (xv_valid_name(e->d_name, 'j')) {
			rc = recover_one(l, e->d_name);
			if (rc)
				break;
		}
	}
	closedir(d);
	return rc;
}
