/* SPDX-License-Identifier: GPL-2.0-only */
/* A permit exists only in the authenticated deputy process. It is scoped
 * to one recipient/session identity tuple and contains neither key material
 * nor a portable bearer credential. Restarting the process forgets it. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "xfile/transport/xfgrant.h"
#include "xfile/identity/device-key.h"
#include "xfile/vault/stream.h"
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef NO_PTHREADS
#include <pthread.h>
#endif

#define LEASE_SECONDS 300
#define LEASE_SLOTS   256

static uint64_t read64(const unsigned char *p)
{
	uint64_t value = 0;
	unsigned i;
	for (i = 0; i < 8; i++)
		value = (value << 8) | p[i];
	return value;
}
static void write64(unsigned char *p, uint64_t value)
{
	unsigned i;
	for (i = 0; i < 8; i++) {
		p[7 - i] = (unsigned char)value;
		value >>= 8;
	}
}
static void tuple(unsigned char *p, const struct xv_item *i)
{
	memcpy(p, i->share, 16);
	memcpy(p + 16, i->version, 16);
	write64(p + 32, i->epoch);
}
static int same_tuple(const struct xv_item *item, const unsigned char *ptr)
{
	return !memcmp(item->share, ptr, 16) && !memcmp(item->version, ptr + 16, 16) &&
	       item->epoch == read64(ptr + 32);
}
static void binding(const struct xv_item *item, unsigned char out[32])
{
	struct xf_sha256_ctx ctx;
	unsigned char fixed[17];
	fixed[0] = (unsigned char)item->kind;
	write64(fixed + 1, item->bytes);
	write64(fixed + 9, item->expires);
	xf_sha256_init(&ctx);
	xf_sha256_update(&ctx, fixed, sizeof(fixed));
	xf_sha256_update(&ctx, item->path, strlen(item->path));
	xf_sha256_final(&ctx, out);
}
struct verify_meta {
	const unsigned char *id, *owner, *bind;
	unsigned char *digest;
	int matched;
};
static int match_meta(const struct xv_item *item, void *data)
{
	struct verify_meta *v = data;
	unsigned char hash[32];
	if (v->owner && (!item->received || memcmp(item->owner, v->owner, 32)))
		return 0;
	if (!same_tuple(item, v->id))
		return 0;
	binding(item, hash);
	if (!memcmp(hash, v->bind, 32)) {
		v->matched = 1;
		if (v->digest)
			memcpy(v->digest, item->digest, 32);
	}
	return 0;
}

/* Only an authenticated owner handles these messages. Identity comes from
 * the Noise session, never from the peer-name or public key in its request. */
int xg_control(const struct xv_stream *ctx, struct xp_session *s,
	       const unsigned char *request, size_t n)
{
	unsigned char reply[65] = { XG_REFUSED };
	uint64_t expiry = 0, epoch;
	size_t reply_size = 1;
	int fd = -1, rc;
	time_t now = time(NULL);
	if (n != 73 && n != 105)
		return 6;
	epoch = read64(request + 33);
	if (request[0] == XG_LEASE && n == 73 && now >= 0 &&
	    !xvs_permit(ctx, s->remote, request + 41, request + 1, request + 17, epoch, &expiry)) {
		uint64_t end = (uint64_t)now + LEASE_SECONDS;
		if (expiry && expiry < end)
			end = expiry;
		if (end > (uint64_t)now) {
			reply[0] = XG_APPROVED;
			write64(reply + 1, end);
			reply_size = 9;
		}
	} else if (request[0] == XG_ISSUE && n == 105) {
		struct verify_meta v = { request + 1, NULL, request + 41, NULL, 0 };
		if (!xvs_list(ctx, s->remote, match_meta, &v) && v.matched &&
		    !xvs_permit(ctx, request + 73, s->remote, request + 1, request + 17, epoch, &expiry) &&
		    !xvs_export(ctx, s->remote, request + 1, request + 17, epoch, &fd, reply + 1)) {
			if (!xvs_digest(ctx, s->remote, request + 1, request + 17, epoch, reply + 33)) {
				reply[0] = XG_MATERIAL;
				reply_size = 65;
			}
			close(fd);
		}
	}
	rc = xp_send(s, reply, reply_size);
	xf_wipe(reply, sizeof(reply));
	return rc;
}

static const struct xp_node *known_owner(const struct xp_profile *p, const unsigned char owner[32])
{
	size_t i;
	for (i = 0; i < p->count; i++)
		if (!memcmp(p->nodes[i].pub, owner, 32))
			return p->nodes + i;
	return NULL;
}
struct lease_scope {
	unsigned char workspace[16], owner[32], delegate[32], recipient[32], id[40];
};
struct lease {
	struct lease_scope scope;
	uint64_t monotonic_end, wall_end, checked;
};
#define LEASE_GROUPS 16
struct lease_group {
	struct lease entries[LEASE_SLOTS / LEASE_GROUPS];
	unsigned next_slot;
#ifndef NO_PTHREADS
	pthread_mutex_t gate;
#endif
};
static struct lease_group groups[LEASE_GROUPS];
#ifndef NO_PTHREADS
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int init_error;
static void init_groups(void)
{
	size_t i;
	for (i = 0; i < LEASE_GROUPS; i++)
		if (pthread_mutex_init(&groups[i].gate, NULL))
			init_error = 1;
}
#endif

static uint64_t monotonic_seconds(void)
{
	struct timespec t;
#ifdef CLOCK_BOOTTIME
	if (clock_gettime(CLOCK_BOOTTIME, &t))
		return 0;
#else
	if (clock_gettime(CLOCK_MONOTONIC, &t))
		return 0;
#endif
	return (uint64_t)t.tv_sec;
}

static int authorize_locked(struct lease_group *group, const struct xp_profile *p, const struct xp_device_key *sk,
		 const unsigned char recipient[32], const struct xv_item *item, int force)
{
	struct lease_scope scope;
	struct lease *cached = NULL;
	struct xp_session s;
	const struct xp_node *owner = known_owner(p, item->owner);
	uint64_t ticks = monotonic_seconds(), deadline = 0;
	time_t now = time(NULL);
	unsigned char req[73] = { XG_LEASE }, resp[9];
	size_t n, i;
	int rc;
	if (!owner || ticks == 0 || now < 0 || (item->expires && item->expires <= (uint64_t)now))
		return 5;
	memcpy(scope.workspace, p->workspace, 16);
	memcpy(scope.owner, item->owner, 32);
	/* The serving process pins its static identity at startup; profile
	 * reloads can remove trust, but cannot change its key mid-session. */
	xp_device_lease_id(sk, scope.delegate);
	memcpy(scope.recipient, recipient, 32);
	tuple(scope.id, item);
	for (i = 0; i < LEASE_SLOTS / LEASE_GROUPS; i++) {
		if (!group->entries[i].monotonic_end || memcmp(&group->entries[i].scope, &scope, sizeof(scope)))
			continue;
		cached = group->entries + i;
		if (cached->monotonic_end <= ticks || cached->wall_end <= (uint64_t)now) {
			memset(cached, 0, sizeof(*cached));
			cached = NULL;
		}
		break;
	}
	if (cached && !force && ticks == cached->checked)
		return 0;
	rc = xp_connect_session(&s, p, owner, sk);
	if (rc) {
		/* Only lack of a route permits using the remaining lifetime.
		 * An authentication failure or a policy denial invalidates it. */
		uint64_t after = monotonic_seconds();
		time_t wall = time(NULL);
		if (rc == 5 && cached && after >= ticks && after < cached->monotonic_end &&
		    wall >= now && (uint64_t)wall < cached->wall_end) {
			cached->checked = after;
			return 0;
		}
		if (cached)
			memset(cached, 0, sizeof(*cached));
		return 5;
	}
	memcpy(req + 1, scope.id, 40);
	memcpy(req + 41, recipient, 32);
	rc = xp_send(&s, req, sizeof(req)) || xp_recv(&s, resp, sizeof(resp), &n);
	xp_disconnect(&s);
	if (!rc && n == 9 && resp[0] == XG_APPROVED)
		deadline = read64(resp + 1);
	if (deadline > (uint64_t)now + LEASE_SECONDS)
		deadline = (uint64_t)now + LEASE_SECONDS;
	if (rc || deadline <= (uint64_t)now) {
		if (cached)
			memset(cached, 0, sizeof(*cached));
		return 5;
	}
	/* A delayed/replayed application response cannot extend the lease:
	 * bind the monotonic window to request START and verify both clocks. */
	if (monotonic_seconds() >= ticks + (deadline - (uint64_t)now) || time(NULL) >= (time_t)deadline)
		return 5;
	if (!cached)
		cached = group->entries + (group->next_slot++ % (LEASE_SLOTS / LEASE_GROUPS));
	cached->scope = scope;
	cached->wall_end = deadline;
	cached->monotonic_end = ticks + deadline - (uint64_t)now;
	cached->checked = ticks;
	return 0;
}

/* Serialize approvals and denials for a scope; unrelated shards never wait for
 * this owner's network. No cache entry pointer crosses the shard boundary. */
int xg_authorize(const struct xp_profile *p, const struct xp_device_key *sk,
		 const unsigned char recipient[32], const struct xv_item *item, int force)
{
	unsigned index = (recipient[0] ^ item->share[0] ^ item->owner[0]) % LEASE_GROUPS;
	struct lease_group *group = groups + index;
	int rc;
#ifndef NO_PTHREADS
	if (pthread_once(&once, init_groups) || init_error || pthread_mutex_lock(&group->gate))
		return 5;
#endif
	rc = authorize_locked(group, p, sk, recipient, item, force);
#ifndef NO_PTHREADS
	pthread_mutex_unlock(&group->gate);
#endif
	return rc;
}
/* The owner's permit and the serving device's own subscription are both
 * live. An already-open immutable descriptor cannot bypass local withdrawal. */
int xg_may_send(const struct xv_stream *ctx, const struct xp_profile *p, const struct xp_device_key *sk,
		const unsigned char recipient[32], const struct xv_item *item, int force)
{
	int fd = -1;
	int rc = xg_authorize(p, sk, recipient, item, force);
	if (!rc)
		rc = xvs_cached(ctx, item->owner, item->share, item->version, item->epoch, &fd, NULL);
	if (fd >= 0)
		close(fd);
	return rc;
}
int xg_recipient_key(const struct xv_stream *ctx, const struct xp_profile *profile,
		     const struct xp_device_key *sk, const unsigned char delegate[32],
		     struct xv_item *item, unsigned char key[32])
{
	const struct xp_node *owner = known_owner(profile, item->owner);
	unsigned char req[105] = { XG_ISSUE }, resp[65];
	struct xp_session s;
	size_t n = 0;
	int rc, fd = -1;
	if (!owner)
		return 5;
	tuple(req + 1, item);
	binding(item, req + 41);
	memcpy(req + 73, delegate, 32);
	rc = xp_connect_session(&s, profile, owner, sk);
	if (rc == 5) {
		/* A disconnected owner cannot introduce a key OR a path. The
		 * only permitted fallback is previously authenticated local state. */
		struct verify_meta v = { req + 1, item->owner, req + 41, item->digest, 0 };
		if (xvs_list(ctx, NULL, match_meta, &v) || !v.matched)
			return 5;
		rc = xvs_cached(ctx, item->owner, item->share, item->version, item->epoch, &fd, key);
		if (!rc)
			close(fd);
		return rc;
	}
	if (rc)
		return rc;
	rc = xp_send(&s, req, sizeof(req));
	if (!rc)
		rc = xp_recv(&s, resp, sizeof(resp), &n);
	xp_disconnect(&s);
	if (!rc) {
		if (n == 1 && resp[0] == XG_REFUSED)
			rc = 5;
		else if (n != 65 || resp[0] != XG_MATERIAL)
			rc = 6;
		else {
			memcpy(key, resp + 1, 32);
			memcpy(item->digest, resp + 33, 32);
		}
	}
	xf_wipe(resp, sizeof(resp));
	return rc;
}
