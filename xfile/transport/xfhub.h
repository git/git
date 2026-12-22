/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_HUB_H
#define XF_HUB_H

#include "xfile/transport/xfpeer_int.h"
#include "xfile/identity/device-key.h"

struct xh_config {
	char endpoint[XP_ENDPOINT];
	unsigned char server[32], token[32], workspace[16];
	int relay_only;
	int git_routes;
	const char *git_root, *git_origin;
	char stun[XP_ENDPOINT];
	unsigned char allowed[XV_ACL][32];
	size_t nr_allowed;
};

struct xh_node {
	char name[XP_ALIAS];
	unsigned char pub[32];
	uint16_t port;
	unsigned char token[32], challenge[16]; /* Git rendezvous grant and request binding. */
	int reverse_fd;
	char **paths;
	size_t nr_paths;
	int single_file; /* Git catalog with one file for one device. */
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
int xh_run(const char *listen, const struct xp_device_key *server_secret,
	   const unsigned char verifier[32], const unsigned char workspace[16]);

#endif
