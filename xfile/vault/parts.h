/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_PARTS_H
#define XFILE_PARTS_H

#include "xfile/vault/stream.h"

struct xv_ctx;
/* Close even on failure. Only discard a successfully locked partial. */
int xv_part_open(struct xv_partial *part, const struct xv_ctx *ctx,
		 const unsigned char marker[XV_PART_MARKER], uint64_t expires);
int xv_gc_parts(const struct xv_ctx *ctx, int discard_all);

#endif
