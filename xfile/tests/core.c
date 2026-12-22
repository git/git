/* SPDX-License-Identifier: GPL-2.0-only */
#define USE_THE_REPOSITORY_VARIABLE
#include "git-compat-util.h"
#include "dir.h"
#include "repository.h"
#include "setup.h"
#include "strbuf.h"
#include "xfile/core/core.h"

#define check_core(expr) do { \
	if (!(expr)) \
		die("core check failed: %s", #expr); \
} while (0)

static int unexpected_event(const struct xv_event *event UNUSED, void *data UNUSED)
{
	die("unexpected audit event before registration");
}

static int count_item(const struct xv_item *item, void *data)
{
	unsigned *count = data;

	check_core(!strcmp(item->path, "model.step"));
	check_core(!strcmp(xfile_item_state(item, 0), "published"));
	check_core(item->epoch == 2 && item->expires == 1);
	check_core(!strcmp(xfile_item_state(item, 1), "expired"));
	(*count)++;
	return 0;
}

/* No listener or terminal. The driver supplies an isolated account. */
int cmd_main(int argc UNUSED, const char **argv UNUSED)
{
	struct xfile_ctx *ctx;
	struct strbuf err = STRBUF_INIT;
	struct xfile_add_options opts = { .local_only = 1, .path = "model.step" };
	struct xv_summary summary = { 0 };
	struct xv_item item = { .expires = 123, .received = 1 };
	uint64_t expiry;
	unsigned count = 0;

	for (int i = XFILE_OK; i <= XFILE_AMBIGUOUS; i++)
		check_core(strcmp(xfile_status_message(i), xfile_status_message(-1)));
	check_core(!xfile_parse_expiry("1h", 10, &expiry) && expiry == 3610);
	check_core(!xfile_parse_expiry("2d", 10, &expiry) && expiry == 172810);
	check_core(xfile_parse_expiry("1h", INT64_MAX, &expiry) == XFILE_INVALID);
	check_core(xfile_parse_expiry("0h", 10, &expiry) == XFILE_INVALID);
	check_core(xfile_parse_expiry("12h!", 10, &expiry) == XFILE_INVALID);
	check_core(!strcmp(xfile_item_state(&item, 122), "sealed"));
	item.materialized = 1;
	check_core(!strcmp(xfile_item_state(&item, 122), "ready"));
	check_core(!strcmp(xfile_item_state(&item, 123), "expired"));

	setup_git_directory(the_repository);
	check_core(!xfile_ctx_open(the_repository, 1, 1, &ctx, &err));
	check_core(!xfile_audit(ctx, unexpected_event, NULL));
	check_core(!file_exists(".git/xfile-instance"));
	check_core(!xfile_add(ctx, &opts, NULL));
	check_core(file_exists(".git/xfile-instance"));
	check_core(!xfile_ctx_prepare(ctx));
	opts.set_expiry = 1;
	opts.expires = 1;
	check_core(!xfile_add(ctx, &opts, NULL));
	check_core(!xfile_list(ctx, count_item, &count) && count == 1);
	check_core(xfile_release(ctx, opts.path) == XFILE_CONFLICT);
	check_core(!xfile_withdraw(ctx, opts.path, &summary));
	check_core(summary.publications == 1);
	check_core(!xfile_list(ctx, count_item, &count) && count == 1);
	check_core(!xfile_release(ctx, opts.path));
	check_core(!xfile_release(ctx, opts.path));
	check_core(!err.len);
	xfile_ctx_free(ctx);
	xfile_ctx_free(NULL);
	strbuf_release(&err);
	return 0;
}
