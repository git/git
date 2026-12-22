/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_DISCOVERY_H
#define XFILE_DISCOVERY_H

#include "xfile/core/core.h"
#include "xfile/transport/xfhub.h"

struct xfile_discovery_request {
	int publish, fetch, stop, prompt;
	int file, dir, all, auto_scope, named, invitation;
	const char *recipient;
};

/*
 * One checkout and request. Probe before opening the vault, verify saved
 * bindings after opening it, and clear the result even on an early exit.
 * The active pointer borrows storage from this structure.
 */
struct xfile_discovery {
	struct xh_config hub, git;
	struct xh_config *active;
	int enrolled, queried, result;
	int direct, use_backend;
};

int xfile_discover(struct repository *repo, const struct xfile_discovery_request *request,
		   struct xfile_discovery *discovery);
int xfile_bind_discovery(struct xfile_ctx *ctx, const struct xfile_discovery_request *request,
			struct xfile_discovery *discovery);
void xfile_discovery_error(void);
void xfile_clear_discovery(struct xfile_discovery *discovery);

#endif
