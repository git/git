#ifndef XF_PEER_H
#define XF_PEER_H
#include "xfile/core/item.h"
#include "xfile/identity/identity.h"
struct xv_stream;
struct xh_config;
struct xh_node;
int xp_link_serve(const struct xv_stream *, const struct xh_config *, const char *name,
		  const struct xv_item *offers, size_t count);
int xp_link_clone(const struct xv_stream *, const struct xh_config *, const struct xh_node *,
		  size_t count, const char *host, const char *dir, const char *file, int all, int sealed);
int xp_serve(const struct xv_stream *, int prebound);
int xp_fetch(const struct xv_stream *ctx, const char *host, const char *dir, const char *file,
	     int list_only, int json, int sealed, const char *turn);
int xp_pick_fetch(const struct xv_stream *ctx, const char *host, int sealed, const char *turn);
#endif
