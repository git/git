/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_VAULT_INTERNAL_H
#define XFILE_VAULT_INTERNAL_H

#include "xfile/vault/xfvault.h"

struct xv_store {
	const char *path, *root;
	unsigned char wrap[32];
};

#endif
