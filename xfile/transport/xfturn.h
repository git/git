/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_TURN_H
#define XFILE_TURN_H

struct xp_session;
struct xp_profile;
struct xp_node;
struct xp_device_key;

int xt_session(struct xp_session *, const struct xp_profile *,
	       const struct xp_node *, const struct xp_device_key *);
void xt_release(void *lease);

#endif
