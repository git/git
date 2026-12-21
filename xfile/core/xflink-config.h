/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_LINK_CONFIG_H
#define XF_LINK_CONFIG_H
#include "xfile/transport/xfhub.h"
struct repository;
void xl_server(const char *key, char out[XP_ENDPOINT]);
int xl_set_server(struct repository *, const char *key, const char *value);
int xl_project(const unsigned char origin[32], const char *worktree, struct xh_config *);
int xl_admin(int argc, const char **argv, const char *worktree);
#endif
