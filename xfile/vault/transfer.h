/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_TRANSFER_H
#define XFILE_TRANSFER_H

#include <stddef.h>
#include "xfile/core/item.h"

struct xv_transfer;
struct xv_link_grant {
	const unsigned char *peer;
	const unsigned char *file_recipient; /* Required for any single-file grant. */
	const struct xv_item *offers;
	size_t count;
};
/* Session views borrow opaque storage. Copies never duplicate the wrap key. */
struct xv_store;
struct xv_ctx {
	const struct xv_store *storage;
	struct xv_transfer *transfer;
	const struct xv_link_grant *link; /* Session-scoped, never serialized. */
};
int xv_matches_root(const struct xv_ctx *ctx, const char *root);
int xv_can_apply(const struct xv_ctx *, const char *path);
int xv_permit(const struct xv_ctx *, const unsigned char delegate[32],
	      const unsigned char recipient[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, uint64_t *expires);
int xv_cached(const struct xv_ctx *, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, int *fd, unsigned char key[32]);
/* NULL recipient lists local records, including expired publications.
 * A non-NULL recipient lists only active publications for that public key.
 * The callback executes under a shared vault lock; do not re-enter the vault. */
int xv_list(const struct xv_ctx *, const unsigned char *recipient, xv_cb, void *);
/* Check a frozen Git-origin catalog under one vault lock. A withdrawn,
 * replaced, or expired record invalidates the key for the entire catalog. */
int xv_check_publication(const struct xv_ctx *, const struct xv_item *, size_t);
int xv_digest(const struct xv_ctx *, const unsigned char recipient[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, unsigned char digest[32]);
int xv_allowed(const struct xv_ctx *, const unsigned char recipient[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch);
int xv_export(const struct xv_ctx *, const unsigned char recipient[32],
	      const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	      int *fd, unsigned char key[32]);
int xv_forget(const struct xv_ctx *, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch);
int xv_apply_cached(const struct xv_ctx *, const struct xv_item *, int sealed, xv_guard, void *);
int xv_restore_mode(const struct xv_ctx *, const struct xv_item *, int sealed, xv_guard, void *);
/*
 * Positioned, complete, authenticated-owner spool. The key comes from a
 * mutually authenticated session. The guard installs the Git protections.
 */
int xv_receive(const struct xv_ctx *, const unsigned char owner[32], const struct xv_item *,
	       const unsigned char key[32], int input_fd, int sealed_only, xv_guard, void *);
#endif
