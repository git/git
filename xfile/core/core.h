#ifndef XFILE_CORE_H
#define XFILE_CORE_H

#include "xfile/core/item.h"

struct repository;
struct strbuf;
struct xfile_ctx;

/* Stable command outcomes, independent of errno and transport messages. */
enum xfile_status {
	XFILE_OK = 0,
	XFILE_FAILED = 1,
	XFILE_INVALID = 2,
	XFILE_CONFLICT = 3,
	XFILE_IDENTITY = 4,
	XFILE_UNAVAILABLE = 5,
	XFILE_INTEGRITY = 6,
	XFILE_IO = 7,
	XFILE_AMBIGUOUS = 8,
};

const char *xfile_status_message(int status);

/*
 * Borrow repo and err until free. Open resolves only the worktree root.
 * The first storage operation validates device paths and unlocks the
 * store. A failed activation is sticky; discard the context to retry.
 * On open failure *out is NULL. Free accepts NULL and clears the key.
 * All operations are synchronous and return the XFile command status.
 */
int xfile_ctx_open(struct repository *repo, int create, int legacy_local,
		   struct xfile_ctx **out, struct strbuf *err);
void xfile_ctx_free(struct xfile_ctx *ctx);

/* Prepare before pairing or writing device bindings. Idempotent. */
int xfile_ctx_prepare(struct xfile_ctx *ctx);

/* Durations use whole hours or days. Caller supplies the reference time. */
int xfile_parse_expiry(const char *text, uint64_t now, uint64_t *expires);
int xfile_item_expired(const struct xv_item *item, uint64_t now);
const char *xfile_item_state(const struct xv_item *item, uint64_t now);

/* Borrowed until teardown. */
const char *xfile_root(const struct xfile_ctx *ctx);
int xfile_gc(struct xfile_ctx *ctx);
int xfile_audit(struct xfile_ctx *ctx, xv_event_cb cb, void *data);

/* All strings and arrays are borrowed for the duration of xfile_add(). */
struct xfile_add_options {
	const char *path;
	const char *const *to, *const *via;
	size_t recipients, delegates;
	uint64_t expires;
	int dry_run, local_only, set_expiry;
};

/* A dry run fills preview without installing a rule. */
int xfile_add(struct xfile_ctx *ctx, const struct xfile_add_options *opts,
	      struct xv_summary *preview);
/* The callback runs under the vault read lock and must not re-enter it. */
int xfile_list(struct xfile_ctx *ctx, xv_cb cb, void *data);
/* NULL path withdraws all entries. Both forms retain files and protection. */
int xfile_withdraw(struct xfile_ctx *ctx, const char *path,
		   struct xv_summary *summary);
int xfile_release(struct xfile_ctx *ctx, const char *path);

#endif
