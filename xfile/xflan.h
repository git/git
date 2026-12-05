#ifndef XF_LAN_H
#define XF_LAN_H
#include "xfpeer_int.h"
int xp_lan_open(const struct xp_profile *);
int xp_lan_accept(int listener, int discovery_fd, const struct xp_profile *);
void xp_lan_resolve(struct xp_profile *, const unsigned char sk[32]);
#endif
