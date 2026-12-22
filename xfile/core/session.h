/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_SESSION_H
#define XFILE_SESSION_H

#include "xfile/core/core.h"

struct xh_config;

/* All arguments are borrowed until return. A NULL config selects the
 * paired profile. Discovery and transfer use the same apply guard. */
struct xfile_fetch_options {
	const char *host, *dir, *file;
	int all, sealed, interactive;
};

int xfile_fetch(struct xfile_ctx *, const struct xh_config *,
		const struct xfile_fetch_options *);
int xfile_available(struct xfile_ctx *, int json);
int xfile_serve(struct xfile_ctx *, int fd);
/* Borrow the frozen selection and an optional prebound listener (-1 to bind). */
int xfile_serve_selection(struct xfile_ctx *, const struct xv_item *, size_t,
			  const unsigned char peer[32], int fd);
int xfile_publish(struct xfile_ctx *, const struct xh_config *, const char *alias,
		  const char *path, int file, int all, int auto_scope, int foreground);
int xfile_stop(struct xfile_ctx *);

#endif
