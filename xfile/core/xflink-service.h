/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_LINK_SERVICE_H
#define XF_LINK_SERVICE_H
#include "xfile/transport/xfhub.h"
struct xv_ctx;
/* The worktree store is already private and bound to the enrolled project. */
int xl_publish(const struct xv_ctx *, const struct xh_config *, const char *alias,
	       const char *path, int file, int all, int auto_scope, int foreground);
int xl_stop(const struct xv_ctx *);
#endif
