/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_BULLETIN_H
#define XF_BULLETIN_H

#include "xfile/transport/xfhub.h"
#include "xfile/transport/xfrgit.h"
#include "xfile/transport/xfrnet.h"

struct xb_owner;
typedef int (*xb_scope_fn)(void *);
typedef void (*xb_reverse_fn)(const struct xg_route *, const unsigned char peer[32],
			      const unsigned char challenge[16], void *);

/* The caller holds the device/project publication lock for this lifetime.
 * A fresh session token is installed in cfg only after the first CAS succeeds.
 * With no pins, a device must prove secret possession and push its request to
 * the project's protected writer namespace. With pins, both conditions apply. */
int xb_start(struct xb_owner **out, const struct xg_remote *remote,
	     struct xh_config *cfg, const char *name, const struct xv_item *offers,
	     size_t count, const struct xg_route *route,
	     const unsigned char (*allow)[32], size_t nallow);
int xb_tick(struct xb_owner *, xb_scope_fn, xb_reverse_fn, void *);
uint64_t xb_renewed(const struct xb_owner *);
int xb_lease_expired(uint64_t issued);
int xb_reconnect(struct xb_owner *, struct xh_config *, const char *name,
		 const struct xv_item *, size_t, const struct xg_route *);
void xb_clear_node(struct xh_node *);
void xb_stop(struct xb_owner *);
/* Release the launcher's copy after a successful background fork. */
void xb_forget(struct xb_owner *);

/* Reads short-lived offers, requests access as this device, and decrypts only
 * replies addressed to its fresh challenge. Returns 5 for no usable grant. */
int xb_lookup(const struct xg_remote *, const struct xh_config *,
	      const char *stun, struct xh_node *out,
	      size_t cap, size_t *count);
#endif
