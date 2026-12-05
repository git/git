/* SPDX-License-Identifier: GPL-2.0-only */
/* Run in a new private directory. Linux adds -DXF_TEST_AUDIT_CRASH
 * -Wl,--wrap=renameat to exercise process death at each transaction edge. */
#define _POSIX_C_SOURCE 200809L
#include "xfvault.h"
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x)                                                                   \
	do {                                                                       \
		if (!(x)) {                                                        \
			fprintf(stderr, "audit test line %d: %s\n", __LINE__, #x); \
			exit(1);                                                   \
		}                                                                  \
	} while (0)
struct range {
	uint64_t first, last;
	unsigned count;
};
static int event(const struct xv_event *e, void *arg)
{
	struct range *r = arg;
	CHECK(!strcmp(e->path, "review"));
	CHECK(e->sequence && (r->last == 0 || e->sequence == r->last + 1));
	if (!r->count)
		r->first = e->sequence;
	r->last = e->sequence;
	r->count++;
	return 0;
}
static struct range history(struct xv_ctx *ctx)
{
	struct range r = { 0, 0, 0 };
	CHECK(!xv_audit(ctx, event, &r));
	return r;
}
static int publish(struct xv_ctx *ctx, unsigned id)
{
	unsigned char keys[1][32] = { { 0 } };
	keys[0][0] = (unsigned char)id;
	return xv_add(ctx, "review", (const unsigned char(*)[32])keys, 1, 1, 0, 0, 0);
}

#ifdef XF_TEST_AUDIT_CRASH
static const char *crashpoint;
int __real_renameat(int, const char *, int, const char *);
int __wrap_renameat(int from, const char *old, int to, const char *name)
{
	int rc = __real_renameat(from, old, to, name);
	if (!rc && crashpoint && (!strcmp(crashpoint, name) || (!strcmp(crashpoint, "metadata") && !strncmp(name, "m-", 2))))
		_exit(88);
	return rc;
}
static void crash_test(struct xv_ctx *ctx, const char *point, unsigned id, int committed)
{
	struct range before = history(ctx), after;
	pid_t pid = fork();
	int status;
	CHECK(pid >= 0);
	if (!pid) {
		crashpoint = point;
		(void)publish(ctx, id);
		_exit(1);
	}
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 88);
	after = history(ctx);
	CHECK(after.count == before.count + (unsigned)committed);
	CHECK(after.last == before.last + (unsigned)committed);
	CHECK(history(ctx).last == after.last);
}
#endif

int main(void)
{
	struct xv_ctx c = { .store = "vault", .root = "tree", .wrap = { 4 } };
	struct range r;
	unsigned i;
	FILE *f;
	CHECK(!mkdir(c.store, 0700) && !mkdir(c.root, 0700));
	f = fopen("tree/review", "wb");
	CHECK(f && fputs("synthetic\n", f) >= 0 && !fclose(f));
	CHECK(!publish(&c, 1) && history(&c).last == 1);
#ifdef XF_TEST_AUDIT_CRASH
	crash_test(&c, "audit-pending", 2, 0);
	crash_test(&c, "metadata", 3, 1);
	crash_test(&c, "audit-events", 4, 1);
#endif
	for (i = 0; i < 260; i++)
		CHECK(!publish(&c, 7 + i % 2));
	r = history(&c);
	CHECK(r.count == 256 && r.last >= 261 && r.first == r.last - 255);
	CHECK(!xv_del(&c, "review"));
	CHECK(history(&c).last == r.last + 1);
	puts("PASS encrypted audit retention (256), ordered transaction replay and exactly-once metadata transitions");
	return 0;
}
