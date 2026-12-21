#ifndef XF_LAN_H
#define XF_LAN_H
#include "xfile/transport/xfpeer_int.h"
#include "xfile/identity/device-key.h"
int xp_lan_open(const struct xp_profile *);
int xp_lan_accept(int listener, int discovery_fd, const struct xp_profile *);
void xp_lan_resolve(struct xp_profile *, const struct xp_device_key *sk);
/* Invitation multicast is scoped separately from existing paired discovery. */
int xi_interface(const char *requested, char out[16]);
int xi_lan_open(const char *iface);
void xi_lan_answer(int fd, const char *iface, const unsigned char origin[32],
		   const char *name, unsigned port);
void xi_probe_reply(int fd, const unsigned char origin[32], const char *alias,
		    int64_t deadline);
int xi_alias_ok(const char alias[XP_ALIAS]);
#endif
