/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_LINK_TRANSPORT_H
#define XF_LINK_TRANSPORT_H
#include "xfile/transport/xfhub.h"
#include "xfile/identity/device-key.h"

#define XP_LINK_BACKLOG 16

int xp_link_accept(struct xp_session *s, int fd, const struct xh_config *cfg,
		   const struct xp_device_key *secret);
int xp_link_connect(struct xp_session *s, const struct xp_profile *p,
		    const struct xp_node *node, const struct xp_device_key *secret, int *relayed);
int xp_link_listen(uint16_t *port);
#endif
