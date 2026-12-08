/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_REMOTE_PUBLISH_H
#define XF_REMOTE_PUBLISH_H
#include "xfhub.h"
int xg_publish_service(const struct xv_ctx *, const struct xh_config *, const char *name,
		       const struct xv_item *, size_t, int state_fd, int foreground,
		       int (*on_ready)(void *), void *data);
#endif
