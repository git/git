/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_CORE_INTERNAL_H
#define XFILE_CORE_INTERNAL_H

#include "xfile/core/core.h"
#include "strbuf.h"
#include "xfile/vault/xfvault.h"

struct xfile_ctx {
	struct repository *repo;
	struct strbuf *err;
	int create, legacy_local;
	int attempted, open_status;
	struct strbuf store, root;
	struct xv_store *storage;
	struct xv_ctx vault;
};

#endif
