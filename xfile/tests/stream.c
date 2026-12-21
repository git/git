/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/vault/xfvault.h"
#include "xfile/vault/stream.h"

/* Keep the checks active in builds with assertions disabled. */
#define check_stream(expr) do { \
	if (!(expr)) \
		die("stream check failed: %s", #expr); \
} while (0)

static int unlock(unsigned char key[32])
{
	return xf_random(key, 32);
}

static int select_item(const struct xv_item *item, void *out)
{
	*(struct xv_item *)out = *item;
	return 0;
}

/* Run with two private stores, no daemon, clock manipulation or network. */
static void check_grants(void)
{
	const unsigned char peers[][32] = { { 1 }, { 2 }, { 3 } };
	struct xv_store *src, *dst;
	struct xv_ctx owner = { 0 }, receiver = { 0 };
	struct xv_transfer transfer = { 0 };
	struct xv_item item = { 0 }, next = { 0 };
	struct xv_stream listener = {
		.mode = XV_SERVE,
		.scope = { .offers = &item, .count = 1, .peer = peers[0],
			   .file_recipient = peers[0] }
	};
	struct xv_stream *bound;
	struct xv_summary summary = { 0 };
	unsigned char key[32];
	uint64_t expires;
	int fd;

	check_stream(!xv_store_open(&src, "source", "work", unlock));
	check_stream(!xv_store_open(&dst, "destination", "target", unlock));
	owner.storage = src;
	receiver.storage = dst;
	check_stream(!xv_add_via(&owner, "sample", peers, 2, 1, 0, 0, 0,
				 peers, 1, 1));
	check_stream(!xv_list(&owner, peers[0], select_item, &item));
	check_stream(item.epoch && !strcmp(item.path, "sample"));
	listener.view = owner;
	bound = xvs_bind(&listener, peers[0]);
	check_stream(bound && !xvs_report_item(&listener, item.share, item.version, item.epoch));
	check_stream(xvs_report_item(bound, item.share, item.version, item.epoch) == &item);
	check_stream(!xvs_report_item(bound, item.share, item.version, item.epoch + 1));
	check_stream(!xv_permit(&owner, peers[0], peers[1], item.share,
				item.version, item.epoch, &expires));
	check_stream(xv_permit(&owner, peers[1], peers[0], item.share,
			       item.version, item.epoch, &expires) == 5);
	check_stream(xv_permit(&owner, peers[0], peers[2], item.share,
			       item.version, item.epoch, &expires) == 5);
	check_stream(xv_export(&owner, peers[2], item.share, item.version,
			       item.epoch, &fd, key) == 5 && fd == -1);
	check_stream(!xv_export(&owner, peers[0], item.share, item.version,
				item.epoch, &fd, key));

	/* Withdrawal invalidates an already authenticated transfer. */
	check_stream(!xv_begin_transfer(&receiver, &transfer));
	check_stream(!xv_clean_report(&receiver, &summary));
	check_stream(xv_receive(&receiver, peers[2], &item, key, fd,
				1, NULL, NULL) == 5);
	check_stream(!xv_begin_transfer(&receiver, &transfer));
	check_stream(!xv_receive(&receiver, peers[2], &item, key, fd,
				 1, NULL, NULL));
	close(fd);
	xf_wipe(key, sizeof(key));

	/* Content is unchanged, but a reduced ACL must revoke old grants. */
	check_stream(!xv_add_via(&owner, "sample", peers + 1, 1, 1, 0, 0, 0,
				 NULL, 0, 0));
	check_stream(!xv_list(&owner, peers[1], select_item, &next));
	check_stream(next.epoch > item.epoch &&
		     !memcmp(next.version, item.version, sizeof(item.version)));
	check_stream(!xvs_report_item(bound, item.share, item.version, item.epoch));
	xvs_unbind(bound);
	check_stream(xv_allowed(&owner, peers[1], next.share, next.version,
				item.epoch) == 5);
	check_stream(xv_allowed(&owner, peers[0], next.share, next.version,
				next.epoch) == 5);
	check_stream(!xv_allowed(&owner, peers[1], next.share, next.version,
				 next.epoch));
	check_stream(!xv_add_via(&owner, "sample", peers, 2, 1, 1, 1, 0,
				 NULL, 0, 0));
	check_stream(!xv_list(&owner, NULL, select_item, &next));
	check_stream(next.expires == 1);
	check_stream(xv_allowed(&owner, peers[1], next.share, next.version,
				next.epoch) == 5);
	check_stream(!xv_gc(&owner) && !xv_gc(&owner));
	xv_store_close(dst);
	xv_store_close(src);
}

int cmd_main(int argc, const char **argv)
{
	unsigned char a[32] = { 1 }, b[32] = { 2 }, key[32] = { 0 };
	struct xv_item item = { .kind = 'f' };
	struct xv_stream listener = {
		.mode = XV_SERVE,
		.scope = { .offers = &item, .count = 1, .peer = a, .file_recipient = a }
	};
	struct xv_stream inventory = { .mode = XV_INVENTORY };
	struct xv_stream fetch = { .mode = XV_FETCH };
	struct xv_stream *s;
	int fd;

	if (argc == 2 && !strcmp(argv[1], "grants")) {
		check_grants();
		return 0;
	}
	check_stream(argc == 1);

	/* These checks must reject the operation before touching any store. */
	check_stream(!xvs_bind(&inventory, a));
	check_stream(!xvs_bind(&fetch, a));
	check_stream(!xvs_bind(&listener, b));
	s = xvs_bind(&listener, a);
	check_stream(s && xvs_scoped(s));
	check_stream(!xvs_bind(s, a));
	check_stream(xvs_export(s, b, a, a, 1, &fd, key) == 5);
	check_stream(xvs_allowed(s, b, a, a, 1) == 5);
	check_stream(xvs_permit(s, a, b, a, a, 1, NULL) == 5);
	check_stream(xvs_list(s, NULL, NULL, NULL) == 5);
	check_stream(xvs_cached(s, a, a, a, 1, &fd, key) == 5);
	check_stream(xvs_forget(s, a, a, a, 1) == 5);
	check_stream(xvs_receive(s, a, &item, key, -1) == 5);
	check_stream(xvs_receive(&inventory, a, &item, key, -1) == 5);
	check_stream(xvs_receive(&fetch, a, &item, key, -1) == 5);
	check_stream(xvs_apply_cached(&inventory, &item) == 5);
	check_stream(xvs_restore_mode(&inventory, &item) == 5);
	check_stream(xvs_can_apply(s, "file") == 5);
	check_stream(xvs_check_publication(&listener, NULL, 0) == 5);
	xvs_unbind(s);
	listener.scope.count = 0;
	check_stream(!xvs_bind(&listener, a));
	listener.scope.count = 1;
	listener.scope.offers = NULL;
	check_stream(!xvs_bind(&listener, a));
	return 0;
}
