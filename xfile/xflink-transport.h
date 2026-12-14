/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_LINK_TRANSPORT_H
#define XF_LINK_TRANSPORT_H
#include "xfhub.h"

#define XP_LINK_BACKLOG 16

int xp_link_accept(struct xp_session *s, int fd, const struct xh_config *cfg,
		   const unsigned char secret[32]);
int xp_link_connect(struct xp_session *s, const struct xp_profile *p,
		    const struct xp_node *node, const unsigned char secret[32], int *relayed);
int xp_link_listen(uint16_t *port);
#endif
