/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_UNICODE_H
#define XF_UNICODE_H
#include <stddef.h>
int xfu_valid_component(const char *, size_t);
int xfu_cmp_component(const char *, size_t, const char *, size_t);
int xfu_cmp_path(const char *, const char *);
int xfu_disk_alias(const char *, const char *);
int xfu_overlap(const char *, const char *);
int xfu_nfd_path(const unsigned char *, size_t, unsigned char *, size_t, size_t *);
#endif
