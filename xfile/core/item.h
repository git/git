/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_ITEM_H
#define XFILE_ITEM_H

#include <stddef.h>
#include <stdint.h>

#define XV_PATH 4096
#define XV_ACL	64

/* A borrowed view of one immutable revision, without vault or session keys. */
struct xv_item {
	char path[XV_PATH];
	unsigned char share[16], version[16], owner[32];
	uint64_t epoch, expires, bytes;
	char kind; /* 'f' or 'd' */
	int received, materialized;
	unsigned char digest[32]; /* frozen SHA-256 from the authenticated owner */
};
typedef int (*xv_guard)(const char *path, char kind, void *);
typedef int (*xv_cb)(const struct xv_item *, void *);

struct xv_summary {
	uint64_t entries, bytes, publications, subscriptions;
};

#define XV_PAIR_MAX 128

struct xv_event {
	uint64_t sequence, timestamp, epoch;
	char operation[24], path[XV_PATH];
	unsigned char share[16], version[16];
	unsigned recipients, delegates, changes;
	unsigned char acl[XV_ACL][32], via[XV_ACL][32];
};
#define XV_AUDIT_CONTENT   1U
#define XV_AUDIT_ACL	   2U
#define XV_AUDIT_DELEGATES 4U
#define XV_AUDIT_TTL	   8U
#define XV_AUDIT_APPLIED   16U
#define XV_AUDIT_REMOVED   32U
typedef int (*xv_event_cb)(const struct xv_event *, void *);

#endif
