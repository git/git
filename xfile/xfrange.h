/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_RANGE_H
#define XF_RANGE_H
#include "xfpeer_int.h"

enum xr_packet {
	XR_LIST = 48, XR_CAPS, XR_OPEN, XR_OWNER, XR_DEPUTY, XR_BLOCK,
	XR_DATA, XR_HASH, XR_FINISH, XR_CONFIRMED, XR_DENIED, XR_BUSY
};
struct xr_receive {
	const struct xv_ctx *vault;
	const struct xp_profile *profile;
	const struct xp_node *source;
	const unsigned char *secret;
	struct xv_item *item;
	unsigned char *key;
	int partdir, datafd, sealed;
	unsigned max_lanes;
	const char *partname;
	xv_guard guard;
	void *guard_arg;
};
int xp_range_serve(const struct xv_ctx *, struct xp_session *, const struct xp_profile *,
		   const unsigned char[32], const unsigned char[32], const unsigned char *, size_t);
int xp_range_fetch(struct xr_receive *, int *discard);
#endif
