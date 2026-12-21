/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_TRANSACTION_INTERNAL_H
#define XFILE_TRANSACTION_INTERNAL_H

#include "wrapper.h"
#include "xfile/vault/vault-internal.h"

#define XV_CHUNK	(4U * 1024U * 1024U)
#define XV_MAX_FILE	((uint64_t)64 << 30)
#define XV_MAX_TREE	((uint64_t)100 << 30)
#define XV_MAX_ITEMS	100000U
#define XV_MAX_MANIFEST (16U << 20)
#define FILEFLAGS	(O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
#define DIRFLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)

/*
 * Private to Vault transactions. A successful xv_enter()
 * borrows the context and must be paired with xv_leave(). Recovery
 * runs inside the exclusive lock and must not re-enter the store.
 * Records contain keys; callers wipe owned copies before returning.
 */
struct record {
	struct xv_item item;
	unsigned char owner[32], key[32], digest[32], applied[32], acl[XV_ACL][32], via[XV_ACL][32];
	unsigned n, nvia, has_applied, link_default;
};
struct locked {
	int dir, lock;
	const struct xv_ctx *ctx;
};

typedef int (*walk_record)(struct locked *, const char *, struct record *, void *);
int xv_enter(struct locked *l, const struct xv_ctx *c, int write_lock);
void xv_leave(struct locked *l);
int xv_lookup(struct locked *l, const char *path, struct record *r, int *found);
int xv_transfer_generation(struct locked *l, unsigned char out[16], int renew);
int xv_new_name(char name[36], char type);
int xv_put_named(struct locked *l, const struct record *r, char type);
int xv_get_record(struct locked *l, const char *name, struct record *r);
int xv_put_record(struct locked *l, const struct record *r);
void xv_objname(char name[36], char type, const unsigned char id[16]);
int xv_valid_name(const char *s, char type);
int xv_records(struct locked *l, walk_record fn, void *arg);
int xv_timed_out(uint64_t expires);
int xv_audit_begin(struct locked *l, const struct record *r, const char *operation,
		       unsigned char mode, unsigned changes, const unsigned char desired[32]);
int xv_audit_replay(struct locked *l);
int xv_parent_at(int root, const char *path, int create, char leaf[256]);
int xv_snapshot(int parent, const char *leaf, struct record *r, int fd,
		unsigned char digest[32], char *kind, uint64_t *bytes);
int xv_extract(int fd, struct record *r, int stage, const char *name);
int xv_remove_tree(int parent, const char *name, unsigned depth);
int xv_recover_pending(struct locked *l);

static inline int xv_at_eof(int fd)
{
	char byte;

	return read_in_full(fd, &byte, 1) == 0;
}

#endif
