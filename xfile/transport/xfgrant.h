/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_GRANT_H
#define XFILE_GRANT_H
#include "xfile/transport/xfpeer_int.h"
#include "xfile/identity/device-key.h"

enum xg_packet {
	XG_LEASE = 32,
	XG_ISSUE,
	XG_APPROVED,
	XG_REFUSED,
	XG_MATERIAL,
	XG_DEPUTY_GET,
	XG_NO_KEY
};
int xp_connect_session(struct xp_session *s, const struct xp_profile *profile,
		       const struct xp_node *node, const struct xp_device_key *sk);
void xp_disconnect(struct xp_session *s);
int xg_control(const struct xv_stream *ctx, struct xp_session *s,
	       const unsigned char *request, size_t n);
int xg_authorize(const struct xp_profile *p, const struct xp_device_key *sk,
		 const unsigned char recipient[32], const struct xv_item *item,
		 int force);
int xg_may_send(const struct xv_stream *, const struct xp_profile *, const struct xp_device_key *sk,
		const unsigned char recipient[32], const struct xv_item *, int force);
int xg_recipient_key(const struct xv_stream *ctx, const struct xp_profile *profile,
		     const struct xp_device_key *sk, const unsigned char delegate[32],
		     struct xv_item *item, unsigned char key[32]);
#endif
