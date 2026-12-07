/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_HUB_H
#define XF_HUB_H

#include "xfpeer_int.h"

struct xh_config {
	char endpoint[XP_ENDPOINT];
	unsigned char server[32], token[32], workspace[16];
	int relay_only;
};

struct xh_node {
	char name[XP_ALIAS];
	unsigned char pub[32];
	uint16_t port;
	char local[64]; /* Private address candidate, same observed egress only. */
	char address[64]; /* Observed by the hub. Reachability is not implied. */
};

/* A list is a snapshot, excludes self and may be empty. An offer blocks
 * until paired or its lease expires. Successful offer/dial return a raw,
 * connected stream: the callers still authenticate the end-to-end peer. */
/* Only the domain-separated admission verifier is needed by a running hub.
 * Group authorization at the data endpoint uses the original group token. */
void xh_admission(const unsigned char group_token[32], unsigned char verifier[32]);
int xh_list(const struct xh_config *, struct xh_node out[XP_MAX_PEERS], size_t *count);
int xh_online(const struct xh_config *, const char *name);
int xh_offer(const struct xh_config *, const char *name, uint16_t port);
int xh_dial(const struct xh_config *, const unsigned char target[32]);
int xh_run(const char *listen, const unsigned char server_secret[32],
	   const unsigned char verifier[32], const unsigned char workspace[16]);

#endif
