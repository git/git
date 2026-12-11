/* SPDX-License-Identifier: GPL-2.0-only */
/* Independently authenticated read lanes over one immutable object. The sparse
 * spool is indexed in ciphertext coordinates; no private path enters its map. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "xfrange.h"
#include "xfgrant.h"
#include "xfrelay.h"
#include "xfrate.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef NO_PTHREADS
#include <pthread.h>
#endif

#define RANGE_SIZE (4U * 1024 * 1024)
#define LANES 4
#define MAP_RECORD 64 /* ciphertext SHA-256 and context-bound MAC; flags are packed separately */
#define XR_OVERHEAD (256ULL * 1024 * 1024)

static void putnum(unsigned char *p, uint64_t n)
{
	unsigned i;
	for (i = 0; i < 8; i++) {
		p[7 - i] = (unsigned char)n;
		n >>= 8;
	}
}
static uint64_t getnum(const unsigned char *p)
{
	uint64_t n = 0;
	unsigned i;
	for (i = 0; i < 8; i++)
		n = n * 256 + p[i];
	return n;
}
static int code(struct xp_session *s, unsigned char b)
{
	return xp_send(s, &b, 1);
}
static int positioned(int fd, unsigned char *buf, size_t n, uint64_t off, int writing)
{
	while (n) {
		ssize_t r = writing ? pwrite(fd, buf, n, (off_t)off) :
				      pread(fd, buf, n, (off_t)off);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return 7;
		buf += r;
		off += (size_t)r;
		n -= (size_t)r;
	}
	return 0;
}
struct serving {
	const struct xv_ctx *ctx;
	const struct xp_profile *profile;
	struct xp_session *s;
	const unsigned char *sk;
	struct xv_item i;
	int deputy;
};
static int current(const struct serving *v, int force)
{
	return v->deputy ? xg_may_send(v->ctx, v->profile, v->sk, v->s->remote, &v->i, force) :
			   xv_allowed(v->ctx, v->s->remote, v->i.share, v->i.version, v->i.epoch);
}
static int send_block(struct serving *v, int fd, uint64_t off, uint64_t left)
{
	struct xf_sha256_ctx hash;
	unsigned char data[XP_FRAME + 1];
	xf_sha256_init(&hash);
	while (left) {
		size_t n = left > XP_FRAME ? XP_FRAME : (size_t)left;
		if (current(v, 0))
			return 5;
		if (positioned(fd, data + 1, n, off, 0))
			return 7;
		xf_sha256_update(&hash, data + 1, n);
		data[0] = XR_DATA;
		if (xp_send(v->s, data, n + 1))
			return 6;
		left -= n;
		off += n;
	}
	if (current(v, 0))
		return 5;
	data[0] = XR_HASH;
	xf_sha256_final(&hash, data + 1);
	return xp_send(v->s, data, 33);
}
int xp_range_serve(const struct xv_ctx *ctx, struct xp_session *s, const struct xp_profile *p,
		   const unsigned char sk[32], const unsigned char pk[32], const unsigned char *req, size_t n)
{
	struct serving v = { .ctx = ctx, .profile = p, .s = s, .sk = sk };
	unsigned char meta[73] = { 0 }, cmd[9];
	struct stat sb;
	int obj = -1, rc, slot;
	uint64_t size;
	if (n != 73 || req[0] != XR_OPEN)
		return 6;
	memcpy(v.i.share, req + 1, 16);
	memcpy(v.i.version, req + 17, 16);
	v.i.epoch = getnum(req + 33);
	memcpy(v.i.owner, req + 41, 32);
	v.deputy = memcmp(v.i.owner, pk, 32) != 0;
	slot = xr_stream_slot(1);
	if (slot < 0)
		return code(s, XR_BUSY);
	if (v.deputy) {
		rc = current(&v, 1);
		if (!rc)
			rc = xv_cached(ctx, v.i.owner, v.i.share, v.i.version, v.i.epoch, &obj, NULL);
		meta[0] = XR_DEPUTY;
	} else {
		rc = xv_export(ctx, s->remote, v.i.share, v.i.version, v.i.epoch, &obj, meta + 9);
		if (!rc)
			rc = xv_digest(ctx, s->remote, v.i.share, v.i.version, v.i.epoch, meta + 41);
		meta[0] = XR_OWNER;
	}
	if (rc) {
		rc = code(s, XR_DENIED);
		goto done;
	}
	if (fstat(obj, &sb) || sb.st_size <= 0) {
		rc = 7;
		goto done;
	}
	size = (uint64_t)sb.st_size;
	putnum(meta + 1, size);
	rc = xp_send(s, meta, v.deputy ? 9 : sizeof(meta));
	xf_wipe(meta + 9, 32);
	while (!rc && !(rc = xp_recv(s, cmd, sizeof(cmd), &n))) {
		uint64_t off;
		if (n == 1 && cmd[0] == XR_FINISH) {
			rc = code(s, current(&v, 1) ? XR_DENIED : XR_CONFIRMED);
			break;
		}
		if (n != 9 || cmd[0] != XR_BLOCK || (off = getnum(cmd + 1)) >= size || off % RANGE_SIZE) {
			rc = 6;
			break;
		}
		rc = send_block(&v, obj, off, size - off > RANGE_SIZE ? RANGE_SIZE : size - off);
		if (rc == 5) {
			rc = code(s, XR_DENIED);
			break;
		}
	}
done:
	xf_wipe(meta, sizeof(meta));
	if (obj >= 0)
		close(obj);
	xr_stream_release(slot);
	return rc;
}

struct transfer {
	struct xr_receive *r;
	uint64_t size;
	unsigned blocks, pending;
	int map;
	unsigned *todo;
#ifndef NO_PTHREADS
	pthread_mutex_t bitmap_lock;
#endif
	unsigned char mapkey[32];
};
struct lane {
	struct transfer *t;
	struct xp_session s;
	unsigned start, stride;
	int connected, rc, slot, denied;
#ifndef NO_PTHREADS
	pthread_t thread;
#endif
};
static int open_lane(struct lane *lane, int first)
{
	struct xr_receive *r = lane->t->r;
	unsigned char req[73] = { XR_OPEN }, meta[73];
	int deputy = memcmp(r->source->pub, r->item->owner, 32) != 0;
	uint64_t size;
	size_t n;
	int rc;
	lane->slot = xr_stream_slot(0);
	if (lane->slot < 0)
		return 8; /* optional lane can be omitted */
	rc = xp_connect_session(&lane->s, r->profile, r->source, r->secret);
	if (rc)
		return rc;
	lane->connected = 1;
	memcpy(req + 1, r->item->share, 16);
	memcpy(req + 17, r->item->version, 16);
	putnum(req + 33, r->item->epoch);
	memcpy(req + 41, r->item->owner, 32);
	if (xp_send(&lane->s, req, sizeof(req)) || xp_recv(&lane->s, meta, sizeof(meta), &n))
		return 6;
	if (n == 1 && meta[0] == XR_DENIED) {
		lane->denied = 1;
		return 5;
	}
	if (n == 1 && meta[0] == XR_BUSY)
		return 8;
	rc = 6;
	if (n != (deputy ? 9U : 73U) || meta[0] != (deputy ? XR_DEPUTY : XR_OWNER))
		goto out;
	size = getnum(meta + 1);
	if (!size || size > r->item->bytes + XR_OVERHEAD || (!first && size != lane->t->size))
		goto out;
	if (!deputy) {
		if (first) {
			memcpy(r->key, meta + 9, 32);
			memcpy(r->item->digest, meta + 41, 32);
		} else if (memcmp(r->key, meta + 9, 32) || memcmp(r->item->digest, meta + 41, 32))
			goto out;
	}
	lane->t->size = size;
	rc = 0;
out:
	xf_wipe(meta, sizeof(meta));
	return rc;
}
static void close_lane(struct lane *lane)
{
	if (lane->connected)
		xp_disconnect(&lane->s);
	if (lane->slot >= 0)
		xr_stream_release(lane->slot);
	lane->slot = -1;
	lane->connected = 0;
}
static int finish_lane(struct lane *lane)
{
	unsigned char reply;
	size_t n;
	if (code(&lane->s, XR_FINISH) || xp_recv(&lane->s, &reply, 1, &n) || n != 1)
		return 6;
	if (reply == XR_DENIED) {
		lane->denied = 1;
		return 5;
	}
	return reply == XR_CONFIRMED ? 0 : 6;
}
static uint64_t block_len(const struct transfer *t, unsigned block)
{
	uint64_t rest = t->size - (uint64_t)block * RANGE_SIZE;
	return rest < RANGE_SIZE ? rest : RANGE_SIZE;
}
static void map_mac(const struct transfer *t, unsigned block, const unsigned char digest[32], unsigned char mac[32])
{
	unsigned char data[48];
	putnum(data, block);
	putnum(data + 8, t->size);
	memcpy(data + 16, digest, 32);
	xf_hmac(t->mapkey, 32, data, sizeof(data), mac);
}
static uint64_t record_offset(const struct transfer *t, unsigned block)
{
	return (t->blocks + 7) / 8 + (uint64_t)block * MAP_RECORD;
}
static int mark_complete(struct transfer *t, unsigned block)
{
	unsigned char bits = 0;
	int rc;
#ifndef NO_PTHREADS
	if (pthread_mutex_lock(&t->bitmap_lock))
		return 7;
#endif
	rc = positioned(t->map, &bits, 1, block / 8, 0);
	bits |= (unsigned char)(1U << (block % 8));
	if (!rc)
		rc = positioned(t->map, &bits, 1, block / 8, 1);
#ifndef NO_PTHREADS
	pthread_mutex_unlock(&t->bitmap_lock);
#endif
	return rc;
}
static int verified_block(const struct transfer *t, unsigned block)
{
	unsigned char rec[MAP_RECORD], mac[32], buf[XP_FRAME], digest[32], bits;
	struct xf_sha256_ctx h;
	uint64_t off = (uint64_t)block * RANGE_SIZE, left = block_len(t, block);
	if (positioned(t->map, &bits, 1, block / 8, 0) || !(bits & (1U << (block % 8))) ||
	    positioned(t->map, rec, sizeof(rec), record_offset(t, block), 0))
		return 0;
	map_mac(t, block, rec, mac);
	if (memcmp(mac, rec + 32, 32))
		return 0;
	xf_sha256_init(&h);
	while (left) {
		size_t len = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
		if (positioned(t->r->datafd, buf, len, off, 0))
			return 0;
		xf_sha256_update(&h, buf, len);
		left -= len;
		off += len;
	}
	xf_sha256_final(&h, digest);
	return !memcmp(rec, digest, 32);
}
static int receive_block(struct lane *lane, unsigned b)
{
	struct transfer *t = lane->t;
	unsigned char cmd[9] = { XR_BLOCK }, msg[XP_FRAME + 1], rec[MAP_RECORD];
	uint64_t off = (uint64_t)b * RANGE_SIZE, left = block_len(t, b);
	struct xf_sha256_ctx h;
	size_t n;
	putnum(cmd + 1, off);
	if (xp_send(&lane->s, cmd, sizeof(cmd)))
		return 6;
	xf_sha256_init(&h);
	while (left) {
		if (xp_recv(&lane->s, msg, sizeof(msg), &n))
			return 6;
		if (n == 1 && msg[0] == XR_DENIED) {
			lane->denied = 1;
			return 5;
		}
		if (n < 2 || msg[0] != XR_DATA || n - 1 > left)
			return 6;
		if (positioned(t->r->datafd, msg + 1, n - 1, off, 1))
			return 7;
		xf_sha256_update(&h, msg + 1, n - 1);
		left -= n - 1;
		off += n - 1;
	}
	xf_sha256_final(&h, rec);
	if (xp_recv(&lane->s, msg, sizeof(msg), &n))
		return 6;
	if (n == 1 && msg[0] == XR_DENIED) {
		lane->denied = 1;
		return 5;
	}
	if (n != 33 || msg[0] != XR_HASH || memcmp(msg + 1, rec, 32))
		return 6;
	map_mac(t, b, rec, rec + 32);
	/* On crash a bit may reach disk before the corresponding pages; the
	 * reader therefore rehashes every authenticated bit before skipping. */
	if (positioned(t->map, rec, sizeof(rec), record_offset(t, b), 1))
		return 7;
	return mark_complete(t, b);
}
static void *run_lane(void *arg)
{
	struct lane *lane = arg;
	unsigned block;
	for (block = lane->start; block < lane->t->pending; block += lane->stride) {
		if ((lane->rc = receive_block(lane, lane->t->todo[block])))
			break;
	}
	if (!lane->rc)
		lane->rc = finish_lane(lane);
	return NULL;
}
static int open_map(struct transfer *t, const char *name)
{
	struct stat st;
	t->map = openat(t->r->partdir, name, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (t->map < 0 || fstat(t->map, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
	    st.st_nlink != 1 || (st.st_mode & 077) || flock(t->map, LOCK_EX | LOCK_NB))
		return 7;
	if (ftruncate(t->map, (off_t)record_offset(t, t->blocks)) || ftruncate(t->r->datafd, (off_t)t->size))
		return 7;
	xf_hmac(t->r->vault->wrap, 32, name, strlen(name), t->mapkey);
	return 0;
}
int xp_range_fetch(struct xr_receive *r, int *discard)
{
	struct transfer t = { .r = r, .map = -1,
#ifndef NO_PTHREADS
		.bitmap_lock = PTHREAD_MUTEX_INITIALIZER
#endif
	};
	struct lane lanes[LANES] = { { .t = NULL } };
	int rc, cache = -1;
	unsigned i, n = 1;
	char mapname[90];
#ifndef NO_PTHREADS
	unsigned started = 0;
	int multiplex = strncmp(r->source->endpoint, "relay:", 6) != 0;
#endif
	for (i = 0; i < LANES; i++) {
		lanes[i].t = &t;
		lanes[i].slot = -1;
	}
	if (strlen(r->partname) != 86)
		return 7;
	memcpy(mapname, r->partname, 81);
	memcpy(mapname + 81, ".bits", 6);
#ifndef NO_PTHREADS
	/* Probe outside any paired stream. Old relays can pair just one
	 * connection, including while a client waits for the grant below. */
	if (!multiplex && r->max_lanes > 1 && r->item->bytes > RANGE_SIZE)
		multiplex = xp_relay_can_multiplex(r->source->endpoint);
#endif
	rc = open_lane(lanes, 1);
	if (rc)
		goto out;
	if (!xv_cached(r->vault, r->item->owner, r->item->share, r->item->version, r->item->epoch, &cache, NULL)) {
		close(cache);
		rc = finish_lane(lanes);
		close_lane(lanes);
		if (rc)
			goto out;
		rc = xv_apply_cached(r->vault, r->item, r->sealed, r->guard, r->guard_arg);
		if (rc != 5 && rc != 6)
			goto out;
		rc = open_lane(lanes, 0);
		if (rc)
			goto out;
	}
	t.blocks = (unsigned)((t.size + RANGE_SIZE - 1) / RANGE_SIZE);
	t.todo = calloc(t.blocks, sizeof(*t.todo));
	if (!t.todo || (rc = open_map(&t, mapname))) {
		rc = 7;
		goto out;
	}
	for (i = 0; i < t.blocks; i++) {
		if (!verified_block(&t, i))
			t.todo[t.pending++] = i;
	}
#ifndef NO_PTHREADS
	if (multiplex) {
		while (n < LANES && n < r->max_lanes && n < t.pending) {
			rc = open_lane(lanes + n, 0);
			if (rc == 8) {
				close_lane(lanes + n);
				rc = 0;
				break;
			}
			if (rc)
				goto out;
			n++;
		}
	}
#endif
	for (i = 0; i < n; i++) {
		lanes[i].start = i;
		lanes[i].stride = n;
	}
#ifndef NO_PTHREADS
	for (i = 1; i < n; i++) {
		if (pthread_create(&lanes[i].thread, NULL, run_lane, lanes + i)) {
			rc = 7;
			break;
		}
		started++;
	}
#endif
	if (!rc)
		run_lane(lanes);
#ifndef NO_PTHREADS
	for (i = 1; i <= started; i++)
		pthread_join(lanes[i].thread, NULL);
#endif
	for (i = 0; i < n; i++)
		if (lanes[i].rc && (!rc || lanes[i].rc == 5))
			rc = lanes[i].rc;
	if (!rc && (fsync(r->datafd) || lseek(r->datafd, 0, SEEK_SET) < 0))
		rc = 7;
	if (!rc) {
		rc = xv_receive(r->vault, r->item->owner, r->item, r->key, r->datafd,
				r->sealed, r->guard, r->guard_arg);
		if (rc == 5 || rc == 6)
			*discard = 1;
	}
out:
	for (i = 0; i < LANES; i++) {
		if (lanes[i].denied)
			*discard = 1;
		close_lane(lanes + i);
	}
	if (!rc)
		*discard = 1;
	if (*discard)
		unlinkat(r->partdir, mapname, 0);
	if (t.map >= 0 && !*discard) {
		if (fsync(r->datafd) || fsync(t.map))
			rc = 7;
	}
	if (t.map >= 0)
		close(t.map);
#ifndef NO_PTHREADS
	pthread_mutex_destroy(&t.bitmap_lock);
#endif
	free(t.todo);
	xf_wipe(t.mapkey, 32);
	return rc == 8 ? 5 : rc;
}
