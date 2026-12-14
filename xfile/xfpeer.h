#ifndef XF_PEER_H
#define XF_PEER_H
#include "xfvault.h"
struct xh_config;
struct xh_node;
int xp_link_serve(const struct xv_ctx *, const struct xh_config *, const char *name,
		  const struct xv_item *offers, size_t count);
int xp_link_clone(const struct xv_ctx *, const struct xh_config *, const struct xh_node *,
		  size_t count, const char *host, const char *dir, const char *file, int all, int sealed,
		  xv_guard, void *);
int xp_gc_parts(const struct xv_ctx *, int discard_all);
void xp_hex(const unsigned char *, size_t, char *);
int xp_pin_state_path(char out[XV_PATH]);
int xp_state_path(char out[XV_PATH]);
int xp_file_path(char out[XV_PATH]);
int xp_bootstrap(int allow_new);
int xp_legacy_local(void);
int xp_wrap(unsigned char out[32]);
int xp_peer_key(const char *alias, unsigned char out[32]);
int xp_check_root(const char *root);
int xp_serve(const struct xv_ctx *, int prebound);
int xp_service(const struct xv_ctx *ctx, int argc, const char **argv);
int xp_fetch(const struct xv_ctx *ctx, const char *host, const char *dir, const char *file,
	     int list_only, int json, int sealed_only, xv_guard guard, void *opaque);
int xp_pick_fetch(const struct xv_ctx *ctx, const char *host, int sealed,
		  xv_guard guard, void *opaque);
int xp_workspace(const char *root,unsigned char out[16]);
#endif
