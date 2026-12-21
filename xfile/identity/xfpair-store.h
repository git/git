/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_PAIR_STORE_H
#define XF_PAIR_STORE_H
#include "xfile/identity/profile.h"

/* Preparing a profile is read-only. A NULL workspace proposes a new sender
 * workspace only when this checkout has no profile. An existing profile wins
 * over the suggested local name and listening endpoint. */
int xp_pair_prepare(const char *root, const char *name, const char *listen,
		    const unsigned char *workspace, struct xp_profile *out);
/* Read-only preflight and durable commit share pinned-peer validation.
 * Both re-read under the directory lock; a changed profile can reject at
 * either stage. */
int xp_pair_check(const struct xp_profile *base, const char *alias,
		  const unsigned char pub[32], const char *endpoint);
int xp_pair_merge(const struct xp_profile *base, const char *alias,
		  const unsigned char pub[32], const char *endpoint);

#endif
