/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_LINK_CONFIG_H
#define XF_LINK_CONFIG_H
#include "xfhub.h"
int xl_project(const unsigned char origin[32], const char *worktree, struct xh_config *);
int xl_admin(int argc, const char **argv, const char *worktree);
#endif
