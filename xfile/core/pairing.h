/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_CORE_PAIRING_H
#define XFILE_CORE_PAIRING_H

#include "xfile/core/core.h"
#include "xfile/identity/profile.h"

/*
 * One invitation or join. Borrow the context, policy and path until
 * completion. The caller owns the resulting array, even on failure.
 * A NULL path selects only directories opted into automatic publication.
 */
struct xfile_pairing {
	struct xfile_ctx *ctx;
	struct xp_profile base;
	struct xv_item *offers;
	size_t count, alloc;
	const char *wanted;
	char kind;
	const struct xh_config *policy;
	unsigned char recipient[32];
	char source[XP_ALIAS], advertised[XP_ALIAS];
	unsigned char origin[32];
};

int xfile_project_origin(struct repository *, unsigned char digest[32]);
int xfile_select_offers(struct xfile_pairing *);
int xfile_link_recipient(struct xfile_ctx *, struct xh_config *, const char *to);
int xfile_check_pair(const unsigned char workspace[16],
		     const struct xp_node *remote, void *data);
int xfile_accept_pair(const unsigned char workspace[16],
		      const struct xp_node *remote, void *data);

#endif
