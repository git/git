/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_STREAM_H
#define XFILE_STREAM_H

#include "xfile/core/item.h"

struct xv_stream;

#define XV_PART_MARKER (16 + 32 + 32 + 16 + 16 + 8 + 1 + 32)

struct xv_partial {
	int dir, fd;
	char name[88];
	unsigned char map_key[32];
};

/* Bind a listener to an authenticated peer. Release each successful bind. */
struct xv_stream *xvs_bind(const struct xv_stream *, const unsigned char peer[32]);
void xvs_unbind(struct xv_stream *);
int xvs_scoped(const struct xv_stream *);
/* Borrow the local name only for a live offer bound to this peer. */
const struct xv_item *xvs_report_item(const struct xv_stream *,
				      const unsigned char share[16],
				      const unsigned char version[16], uint64_t epoch);
int xvs_matches_root(const struct xv_stream *, const char *root);
int xvs_check_publication(const struct xv_stream *, const struct xv_item *, size_t);

/* A NULL recipient enumerates subscriptions only. */
int xvs_list(const struct xv_stream *, const unsigned char *recipient, xv_cb, void *);
int xvs_permit(const struct xv_stream *s, const unsigned char delegate[32],
	       const unsigned char recipient[32], const unsigned char share[16],
	       const unsigned char version[16], uint64_t epoch, uint64_t *expires);
int xvs_digest(const struct xv_stream *s, const unsigned char peer[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	       unsigned char digest[32]);
int xvs_allowed(const struct xv_stream *s, const unsigned char peer[32],
		const unsigned char share[16], const unsigned char version[16], uint64_t epoch);
int xvs_export(const struct xv_stream *s, const unsigned char peer[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	       int *fd, unsigned char key[32]);
int xvs_cached(const struct xv_stream *s, const unsigned char owner[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	       int *fd, unsigned char key[32]);

/* Inventory refreshes may invalidate a withdrawn subscription. */
int xvs_forget(const struct xv_stream *s, const unsigned char owner[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch);

/* Only fetch streams can write. Core has already fixed the apply policy. */
int xvs_can_apply(const struct xv_stream *s, const char *path);
int xvs_part_open(struct xv_partial *part, const struct xv_stream *s,
		  const unsigned char marker[XV_PART_MARKER], uint64_t expires);
void xv_part_close(struct xv_partial *part, int discard);
int xvs_apply_cached(const struct xv_stream *s, const struct xv_item *item);
int xvs_restore_mode(const struct xv_stream *s, const struct xv_item *item);
int xvs_receive(const struct xv_stream *s, const unsigned char owner[32],
		const struct xv_item *item, const unsigned char key[32], int fd);

#endif
