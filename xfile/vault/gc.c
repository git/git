/* SPDX-License-Identifier: GPL-2.0-only */
#include "xfile/core/posix-dir.h"
#include "xfile/vault/transaction-internal.h"

struct refs {
	unsigned char (*v)[16];
	size_t n, cap;
};
static int ref_record(struct locked *l, const char *name, struct record *r, void *arg)
{
	struct refs *refs = arg;
	(void)l;
	(void)name;
	if (xv_timed_out(r->item.expires))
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
	if (!xv_timed_out(r->item.expires) ||
	    (refs->n && bsearch(r->item.version, refs->v, refs->n, 16, id_cmp)))
		return 0;
	xv_objname(obj, 'v', r->item.version);
	if (fstatat(l->dir, obj, &st, AT_SYMLINK_NOFOLLOW))
		return errno == ENOENT ? 0 : 7;
	rc = xv_audit_begin(l, r, "expire-gc", 'G', XV_AUDIT_REMOVED, absent);
	if (rc)
		return rc;
	removed = unlinkat(l->dir, obj, 0) || fsync(l->dir);
	rc = xv_audit_replay(l);
	return rc ? rc : (removed ? 7 : 0);
}

int xv_gc(const struct xv_ctx *c)
{
	struct locked l;
	struct refs refs = { NULL, 0, 0 };
	DIR *d = NULL;
	struct dirent *e;
	int fd, rc = xv_enter(&l, c, 1);
	if (rc)
		return rc;
	rc = xv_records(&l, ref_record, &refs);
	if (rc)
		goto out;
	QSORT(refs.v, refs.n, id_cmp);
	rc = xv_records(&l, expire_blob, &refs);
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
		if (xv_valid_name(name, 'v')) {
			unsigned i;
			unsigned char id[16];
			for (i = 0; i < 16; i++) {
				unsigned char a = name[2 + i * 2], b = name[3 + i * 2];
				id[i] = (unsigned char)(((a <= '9' ? a - '0' : a - 'a' + 10) << 4) | (b <= '9' ? b - '0' : b - 'a' + 10));
			}
			if (refs.n && bsearch(id, refs.v, refs.n, 16, id_cmp))
				continue;
		} else if (!xv_valid_name(name, 't') && !xv_valid_name(name, 's'))
			continue;
		rc = xv_remove_tree(l.dir, name, 0);
		if (rc)
			break;
	}
	if (!rc && fsync(l.dir))
		rc = 7;
out:
	if (d)
		closedir(d);
	free(refs.v);
	xv_leave(&l);
	return rc;
}
