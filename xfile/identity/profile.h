/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_PROFILE_H
#define XFILE_PROFILE_H

#include "xfile/identity/identity.h"

#define XP_MAX_PEERS 64
#define XP_ENDPOINT  512
#define XP_ALIAS     64

struct xp_node {
	char alias[XP_ALIAS], endpoint[XP_ENDPOINT];
	unsigned char pub[32];
	int prefer_relay; /* Chosen on successful authenticated inventory. */
};
struct xh_config;
struct xh_node;
struct xp_profile {
	char root[XV_PATH], name[XP_ALIAS], listen[XP_ENDPOINT], discovery[16];
	unsigned char workspace[16];
	struct xp_node nodes[XP_MAX_PEERS];
	size_t count;
	const struct xh_config *link; /* Transient authenticated routing for link/clone. */
	const struct xh_node *linked_nodes;
	const char *turn; /* Borrowed protected setting, never serialized. */
	int pair_existing; /* Local snapshot flag, never serialized. */
};

void xp_hex(const unsigned char *, size_t, char *);
int xp_device_name(char name[XP_ALIAS]);
int xp_load_profile(struct xp_profile *);

int xp_turn_key(const char *server, char user[128], char realm[128], unsigned char key[32]);
int xp_ident(int init);
int xp_config(const char *path, int save);
int xp_home(char out[XV_PATH]);
int xp_decode_hex(const char *, unsigned char *, size_t);
int xp_endpoint(const char *value, char *host, size_t hostcap, char port[6]);

#endif
