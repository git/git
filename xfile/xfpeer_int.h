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
};
struct xp_profile {
	char root[XV_PATH], name[XP_ALIAS], listen[XP_ENDPOINT], discovery[16];
	unsigned char workspace[16];
	struct xp_node nodes[XP_MAX_PEERS];
	size_t count;
};
struct xp_session {
	int fd;
	unsigned char send_key[32], recv_key[32], remote[32];
	uint64_t send_ctr, recv_ctr;
};
int xp_handshake(struct xp_session *, int fd, int initiator, const unsigned char secret[32],
		 const unsigned char responder[32], const unsigned char workspace[16]);
int xp_send(struct xp_session *, const void *, size_t);
int xp_recv(struct xp_session *, void *, size_t, size_t *);
int xp_load_profile(struct xp_profile *);
int xp_load_secret(unsigned char secret[32]);
int xp_ident(int init);
int xp_config(const char *path, int save);
int xp_home(char out[XV_PATH]);
int xp_decode_hex(const char *, unsigned char *, size_t);
void xp_hex(const unsigned char *, size_t, char *);
int xp_endpoint(const char *value, char *host, size_t hostcap, char port[6]);
#endif
