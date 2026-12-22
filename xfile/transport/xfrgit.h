/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_REMOTE_GIT_H
#define XFILE_REMOTE_GIT_H

#include <stddef.h>

#define XG_RECORD_MAX 65536
struct xg_remote {
	const char *root;
	const char *url;
	int foreground_client; /* Single-threaded discovery before starting data lanes. */
};
struct xg_ref {
	char name[180];
	char oid[65];
};

/* Prefixes are full mailbox directory names ending in '/', or exact refs.
 * The URL is the exact origin pinned at the start of the operation. */
int xg_list(const struct xg_remote *, const char *prefix, struct xg_ref *,
	    size_t cap, size_t *nr);
int xg_read(const struct xg_remote *, const struct xg_ref *, void *,
	    size_t cap, size_t *len);
/* Empty expected OID creates a ref. Otherwise all writes require a lease. */
int xg_put(const struct xg_remote *, const char *name, const void *, size_t len,
	   const char *old_oid_or_empty, char result_oid[65]);
int xg_drop(const struct xg_remote *, const struct xg_ref *);
#endif
