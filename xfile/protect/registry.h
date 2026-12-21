/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_REGISTRY_H
#define XFILE_REGISTRY_H

struct repository;

/* Engine only. The caller serializes registration with the index lock. */
int xfile_tracked(struct repository *r, const char *path);
int xfile_install_rule(struct repository *r, const char *path, char kind);
int xfile_release_rule(struct repository *r, const char *path);
#endif
