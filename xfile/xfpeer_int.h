#ifndef XF_PEER_INT_H
#define XF_PEER_INT_H
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include "xfpeer.h"
#include "xfcrypto.h"
#define XP_MAX_PEERS 64
#define XP_ENDPOINT  512
#define XP_ALIAS     64
#define XP_FRAME     32768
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
	int pair_existing; /* Local snapshot flag, never serialized. */
};
struct xp_session {
	int fd;
	unsigned char send_key[32], recv_key[32], remote[32];
	uint64_t send_ctr, recv_ctr;
	int64_t deadline_ms; /* absolute CLOCK_MONOTONIC milliseconds, zero for ordinary peer I/O */
};
int xp_handshake(struct xp_session *, int fd, int initiator, const unsigned char secret[32],
		 const unsigned char responder[32], const unsigned char workspace[16]);
int xp_handshake_until(struct xp_session *, int fd, int initiator,
		       const unsigned char secret[32], const unsigned char responder[32],
		       const unsigned char workspace[16], int64_t deadline_ms);
int64_t xp_monotonic_ms(void);
int xp_pair_io(int fd, void *buf, size_t n, int writing, int64_t deadline);
int xp_send(struct xp_session *, const void *, size_t);
int xp_recv(struct xp_session *, void *, size_t, size_t *);
int xp_device_name(char name[XP_ALIAS]);
int xp_load_profile(struct xp_profile *);
int xp_load_secret(unsigned char secret[32]);
int xp_ident(int init);
int xp_config(const char *path, int save);
int xp_home(char out[XV_PATH]);
int xp_decode_hex(const char *, unsigned char *, size_t);
int xp_endpoint(const char *value, char *host, size_t hostcap, char port[6]);
#endif
