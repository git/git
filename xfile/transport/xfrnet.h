/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_REMOTE_NET_H
#define XFILE_REMOTE_NET_H

#include "xfile/transport/xfhub.h"
#include "xfile/identity/device-key.h"

struct xg_route {
	char lan[64], wan[64];
	uint16_t port;
};

/* Returns an owned TCP listener. STUN discovers only an address hint. */
int xn_open(struct xg_route *route, const char *stun);
/* Reuse this clone's observation; each destination still gets its own port. */
int xn_listen_like(struct xg_route *route, const struct xg_route *observation);
int xn_socket_options(int);
int xn_dial(const char *address, uint16_t port);
/* Borrow the device handle from the launcher. Signal readiness through
 * ready_fd only after the worker has initialized its listener. */
int xn_serve(const struct xv_stream *, const struct xh_config *, const struct xv_item *,
	     size_t, int listener, const struct xp_device_key *secret, int ready_fd, int background,
	     int (*allowed)(void *, const unsigned char[32]), void *);
int xn_reverse_serve(const struct xv_stream *, const struct xh_config *, const struct xv_item *,
		     size_t, const struct xg_route *, const unsigned char recipient[32],
		     const unsigned char challenge[16], uint64_t until_epoch,
		     const struct xp_device_key *secret);
int xn_reverse_offer(int fd, const unsigned char token[32], const unsigned char publisher[32],
		     const unsigned char recipient[32], const unsigned char challenge[16],
		     int64_t deadline);
int xn_reverse_take(const struct xh_node *, const struct xp_device_key *secret);

#endif
