/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_RANGE_H
#define XF_RANGE_H
#include "xfile/core/item.h"
struct xp_session;

enum xr_packet {
	XR_LIST = 48, XR_CAPS, XR_OPEN, XR_OWNER, XR_DEPUTY, XR_BLOCK,
	XR_DATA, XR_HASH, XR_FINISH, XR_CONFIRMED, XR_DENIED, XR_BUSY
};
/*
 * One synchronous download. The caller owns the item and open spool.
 * Only the peer adapter can open a session, bind metadata to the selected
 * item or commit it. Only progress may run on a worker lane. After a TURN
 * disconnect, metadata must still match the first authenticated response.
 */
struct xr_receive {
	void *context;
	int (*connect)(void *, struct xp_session *);
	int (*metadata)(void *, const unsigned char *, int first);
	int (*cached)(void *);
	int (*apply)(void *, int from_cache);
	/* Serialized counts of verified ciphertext, including resumed ranges. */
	void (*progress)(void *, uint64_t, uint64_t);
	const unsigned char *map_key; /* One bitmap, borrowed until return. */
	const struct xv_item *item;
	const char *endpoint;
	int deputy, partdir, datafd;
	unsigned max_lanes;
	const char *partname;
};
int xp_range_fetch(struct xr_receive *, int *discard);
#endif
