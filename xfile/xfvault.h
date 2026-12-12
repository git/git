#ifndef XF_VAULT_H
#define XF_VAULT_H
#include <stddef.h>
#include <stdint.h>
#define XV_PATH 4096
#define XV_ACL	64
struct xv_transfer {
	unsigned char generation[16];
	void (*release_guard)(void *);
};
struct xv_item;
struct xv_link_grant {
	const unsigned char *peer;
	const unsigned char *file_recipient; /* Only a Git-mode single-device pin. */
	const struct xv_item *offers;
	size_t count;
};
struct xv_ctx {
	const char *store, *root;
	unsigned char wrap[32];
	struct xv_transfer *transfer;
	const struct xv_link_grant *link; /* Session-scoped, never serialized. */
};
struct xv_item {
	char path[XV_PATH];
	unsigned char share[16], version[16], owner[32];
	uint64_t epoch, expires, bytes;
	char kind; /* 'f' or 'd' */
	int received, materialized;
	unsigned char digest[32]; /* frozen SHA-256 from the authenticated owner */
};
typedef int (*xv_cb)(const struct xv_item *, void *);
typedef int (*xv_guard)(const char *path, char kind, void *);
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
int xv_audit(const struct xv_ctx *, xv_event_cb, void *);
int xv_stored_path_ok(const char *);
int xv_path_ok(const char *path);
int xv_begin_transfer(struct xv_ctx *, struct xv_transfer *);
int xv_can_apply(const struct xv_ctx *, const char *path);
int xv_add(const struct xv_ctx *, const char *, const unsigned char (*)[32],
	   size_t, int replace_acl, uint64_t expires, int set_expiry, int dry_run);
int xv_add_via(const struct xv_ctx *, const char *, const unsigned char (*)[32],
	       size_t, int replace_acl, uint64_t expires, int set_expiry, int dry_run,
	       const unsigned char (*via)[32], size_t nvia, int replace_via);
/* A confirmed invitation authorizes only the offered immutable directory
 * records. Preflight and publication share the worktree vault lock. */
#define XV_PAIR_MAX 128
int xv_pair_grant(const struct xv_ctx *, const struct xv_item *offers, size_t count,
		  const unsigned char pub[32]);
int xv_permit(const struct xv_ctx *, const unsigned char delegate[32],
	      const unsigned char recipient[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, uint64_t *expires);
int xv_cached(const struct xv_ctx *, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, int *fd, unsigned char key[32]);
struct xv_summary {
	uint64_t entries, bytes, publications, subscriptions;
};
int xv_preview(const struct xv_ctx *, const char *path, struct xv_summary *);
int xv_clean_report(const struct xv_ctx *, struct xv_summary *);
int xv_del_report(const struct xv_ctx *, const char *, struct xv_summary *);
int xv_del(const struct xv_ctx *, const char *);
int xv_clean(const struct xv_ctx *);
int xv_gc(const struct xv_ctx *);
/* NULL recipient lists local records, including expired publications.
 * A non-NULL recipient lists only active publications for that public key.
 * The callback executes under a shared vault lock; do not re-enter the vault. */
int xv_list(const struct xv_ctx *, const unsigned char *recipient, xv_cb, void *);
/* Local owned snapshots explicitly eligible for automatic project sharing. */
int xv_list_linkable(const struct xv_ctx *, xv_cb, void *);
/* Check a frozen Git-origin catalog under one vault lock. A withdrawn,
 * replaced, or expired record invalidates the key for the entire catalog. */
int xv_check_publication(const struct xv_ctx *, const struct xv_item *, size_t);
int xv_digest(const struct xv_ctx *, const unsigned char recipient[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch, unsigned char digest[32]);
int xv_allowed(const struct xv_ctx *, const unsigned char recipient[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch);
int xv_export(const struct xv_ctx *, const unsigned char recipient[32],
	      const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	      int *fd, unsigned char key[32]);
/* Positioned, complete, authenticated-owner spool; key comes from a mutually
 * authenticated session. 'guard' installs and verifies the Git protections. */
int xv_forget(const struct xv_ctx *, const unsigned char owner[32], const unsigned char share[16],
	      const unsigned char version[16], uint64_t epoch);
int xv_apply_cached(const struct xv_ctx *, const struct xv_item *, int sealed, xv_guard, void *);
int xv_restore_mode(const struct xv_ctx *, const struct xv_item *, int sealed, xv_guard, void *);
int xv_restore(const struct xv_ctx *, const struct xv_item *, xv_guard, void *);
int xv_receive(const struct xv_ctx *, const unsigned char owner[32], const struct xv_item *,
	       const unsigned char key[32], int input_fd, int sealed_only, xv_guard, void *);
#endif
