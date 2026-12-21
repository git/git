#ifndef XF_VAULT_H
#define XF_VAULT_H
#include <stddef.h>
#include <stdint.h>
#include "xfile/vault/transfer.h"

/*
 * The owner keeps path and root alive until close. Transfer views borrow
 * the resulting store and must not outlive it. Failure leaves *out NULL.
 */
int xv_store_open(struct xv_store **out, const char *path, const char *root,
		  int (*unlock)(unsigned char key[32]));
void xv_store_close(struct xv_store *store);

/*
 * Construct streams only in Core. All pointers are borrowed for the duration
 * of a synchronous operation, including its joined workers. Never install a
 * guard supplied by the network side.
 */
struct xv_stream {
	struct xv_ctx view;
	enum { XV_INVENTORY, XV_FETCH, XV_SERVE } mode;
	const unsigned char *recipient;
	struct xv_link_grant scope;
	int sealed;
	xv_guard guard;
	void *guard_data;
};

struct xv_transfer {
	unsigned char generation[16];
	void (*release_guard)(void *);
};
const char *xv_store_path(const struct xv_ctx *ctx);
int xv_audit(const struct xv_ctx *, xv_event_cb, void *);
int xv_begin_transfer(struct xv_ctx *, struct xv_transfer *);
int xv_add_via(const struct xv_ctx *, const char *, const unsigned char (*)[32],
	       size_t, int replace_acl, uint64_t expires, int set_expiry, int dry_run,
	       const unsigned char (*via)[32], size_t nvia, int replace_via);
/* A confirmed invitation authorizes only the offered immutable directory
 * records. Preflight and publication share the worktree vault lock. */
int xv_pair_grant(const struct xv_ctx *, const struct xv_item *offers, size_t count,
		  const unsigned char pub[32]);
int xv_preview(const struct xv_ctx *, const char *path, struct xv_summary *);
int xv_clean_report(const struct xv_ctx *, struct xv_summary *);
int xv_del_report(const struct xv_ctx *, const char *, struct xv_summary *);
int xv_gc(const struct xv_ctx *);
/*
 * Recover and check under the exclusive vault lock. Like receive, the
 * action may try the index lock without waiting. Never re-enter the vault.
 */
int xv_if_unused(const struct xv_ctx *ctx, const char *path,
		 int (*action)(const char *, void *), void *data);
/* Local owned snapshots explicitly eligible for automatic project sharing. */
int xv_list_linkable(const struct xv_ctx *, xv_cb, void *);
#endif
