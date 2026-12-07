/* SPDX-License-Identifier: GPL-2.0-only */
/* Run in an empty private directory. On Linux an optional linker wrapper
 * interrupts a grant between its first and last record installation. */
#define _POSIX_C_SOURCE 200809L
#include "xfvault.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

struct snapshot {
	struct xv_item offers[2];
	unsigned count;
};

static int read_offer(const struct xv_item *item, void *arg)
{
	struct snapshot *s = arg;
	CHECK(s->count < 2 && item->kind == 'd');
	s->offers[s->count++] = *item;
	return 0;
}

static struct snapshot list(const struct xv_ctx *ctx, const unsigned char *key)
{
	struct snapshot s = { 0 };
	CHECK(!xv_list(ctx, key, read_offer, &s));
	return s;
}

struct audit_state {
	unsigned events;
	int verify_grant;
	const unsigned char *original, *recipient;
};

static int check_event(const struct xv_event *e, void *arg)
{
	struct audit_state *state = arg;
	state->events++;
	if (state->verify_grant && e->sequence > 2) {
		CHECK(e->recipients == 2 && e->delegates == 1);
		CHECK(!memcmp(e->acl[0], state->original, 32) && !memcmp(e->acl[1], state->recipient, 32));
		CHECK(!memcmp(e->via[0], state->original, 32) && e->changes == XV_AUDIT_ACL);
		CHECK(!strcmp(e->operation, "change-policy") && e->epoch == 2);
	}
	return 0;
}

#ifdef XF_TEST_PAIR_CRASH
static int interrupt_after_record;
int __real_renameat(int, const char *, int, const char *);
int __wrap_renameat(int from, const char *src, int to, const char *dst)
{
	int rc = __real_renameat(from, src, to, dst);
	if (!rc && interrupt_after_record && !strncmp(dst, "m-", 2))
		_exit(88);
	return rc;
}
#endif

int main(void)
{
	struct xv_ctx c = { .store = "vault", .root = "tree", .wrap = { 5 } };
	const unsigned char original[][32] = { { 1 } }, recipient[32] = { 2 }, other[32] = { 3 };
	uint64_t expires = (uint64_t)time(NULL) + 3600;
	struct audit_state audit = { .original = original[0], .recipient = recipient };
	struct snapshot before, after, inside;
	const char *names[] = { "part", "drawings" };
	size_t i;
	int fd;
	CHECK(!mkdir(c.root, 0700) && !mkdir(c.store, 0700));
	CHECK(!mkdir("tree/part", 0700) && !mkdir("tree/drawings", 0700));
	for (i = 0; i < 2; i++)
		CHECK(!xv_add_via(&c, names[i], original, 1, 1, expires, 1, 0, original, 1, 1));
	before = list(&c, NULL);
	CHECK(before.count == 2);

	/* The second item changed policy after the offer. No partial grant. */
	before.offers[1].epoch++;
	CHECK(xv_pair_grant(&c, before.offers, 2, recipient) == 3);
	CHECK(!list(&c, recipient).count && list(&c, original[0]).count == 2);
	before.offers[1].epoch--;
	CHECK(!xv_audit(&c, check_event, &audit) && audit.events == 2);
#ifdef XF_TEST_PAIR_CRASH
	{
		int status;
		pid_t child = fork();
		CHECK(child >= 0);
		if (!child) {
			interrupt_after_record = 1;
			(void)xv_pair_grant(&c, before.offers, 2, recipient);
			_exit(1);
		}
		CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 88);
		CHECK(!access("vault/pair-grants", F_OK));
	}
#else
	CHECK(!xv_pair_grant(&c, before.offers, 2, recipient));
#endif

	/* The first reader after the crash must recover both authorizations. */
	after = list(&c, recipient);
	CHECK(after.count == 2 && list(&c, original[0]).count == 2 && !list(&c, other).count);
	for (i = 0; i < after.count; i++) {
		struct xv_item *p = &after.offers[i];
		uint64_t lease = 0;
		CHECK(p->expires == expires && p->epoch == 2);
		CHECK(!xv_permit(&c, original[0], recipient, p->share, p->version, p->epoch, &lease));
	}
	CHECK(!xv_pair_grant(&c, before.offers, 2, recipient));
	audit.events = 0;
	audit.verify_grant = 1;
	CHECK(!xv_audit(&c, check_event, &audit) && audit.events == 4);

	/* An invalid pending transaction must block both readers and writers. */
	fd = open("vault/pair-grants", O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0 && write(fd, "broken", 6) == 6 && !close(fd));
	memset(&inside, 0, sizeof(inside));
	CHECK(xv_list(&c, recipient, read_offer, &inside) == 6 && !inside.count);
	CHECK(xv_pair_grant(&c, before.offers, 2, other) == 6);
	puts("PASS pairing grant preflight, replay, idempotence, ACL/delegate/expiry preservation and corrupt intent refusal");
	return 0;
}
