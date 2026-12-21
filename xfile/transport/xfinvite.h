/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_INVITE_H
#define XF_INVITE_H

#include "xfile/transport/xfpeer_int.h"

#define XI_MAX 12
#define XI_DEFAULT_INVITE_PORT 47361
struct xi_candidate {
	char name[XP_ALIAS], endpoint[64];
};
typedef int (*xi_accept_fn)(const unsigned char workspace[16],
			    const struct xp_node *remote, void *data);

/* Discovery labels and address hints are untrusted until xi_join succeeds. */
size_t xi_discover(const char *iface, const unsigned char origin[32],
		   struct xi_candidate out[XI_MAX]);
int xi_offer(const char *iface, unsigned invite_port, unsigned data_port,
	     const char *alias, const unsigned char workspace[16],
	     const unsigned char origin[32], int compare, xi_accept_fn save, void *data);
int xi_join(const char *endpoint, const char *alias, const unsigned char origin[32],
	    int compare, xi_accept_fn check, xi_accept_fn save, void *data);
#endif
