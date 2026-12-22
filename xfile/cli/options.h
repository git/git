/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_CLI_OPTIONS_H
#define XFILE_CLI_OPTIONS_H

#include "xfile/core/item.h"

struct options {
	const char *path, *host, *dir, *file, *to[XV_ACL], *via[XV_ACL];
	size_t recipients, delegates;
	uint64_t expires;
	int dry, local, ttl, available, json, sealed;
	const char *iface, *connect, *name;
	int interactive, all, code, foreground, stop;
	int auto_scope;
	unsigned port, data_port, timeout;
};

/* Borrow option values from argv. The caller zero-initializes the result. */
int xfile_parse_options(int argc, const char **argv, struct options *o);

#endif
