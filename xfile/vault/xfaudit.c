/* SPDX-License-Identifier: GPL-2.0-only */
/* Bounded, authenticated local audit. A write-ahead intent makes the audit
 * event and vault state mutation recoverable across a crash on either side
 * of the metadata rename. Data and wrapping keys are never event fields. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
# define _DARWIN_C_SOURCE 1
#endif
#ifndef _POSIX_C_SOURCE
# define _POSIX_C_SOURCE 200809L
#endif
#include "xfile/vault/xfaudit.h"
#include "xfile/protect/validate.h"
#include "xfile/core/item.h"
#include "xfile/crypto/xfcrypto.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define AUDIT_KEEP 256U
#define EVENT_MAX  (XV_PATH + 2U * XV_ACL * 32U + 128U)
#define LOG_MAX	   (16U + AUDIT_KEEP * (4U + EVENT_MAX))
#define JOURNAL	   "audit-pending"
#define LOG	   "audit-events"

struct window {
	unsigned char *bytes;
	size_t len, oldest_size, last_pos, last_size;
	uint64_t last;
	unsigned count;
};

static uint32_t get4(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void set4(unsigned char *p, uint32_t v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}
static uint64_t get8(const unsigned char *p)
{
	return ((uint64_t)get4(p) << 32) | get4(p + 4);
}
static void set8(unsigned char *p, uint64_t v)
{
	set4(p, (uint32_t)(v >> 32));
	set4(p + 4, (uint32_t)v);
}
static int transfer(int fd, int writing, unsigned char *p, size_t n)
{
	while (n) {
		ssize_t got = writing ? write(fd, p, n) : read(fd, p, n);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return 7;
		p += got;
		n -= (size_t)got;
	}
	return 0;
}

static int encryption_key(const unsigned char wrap[32], const unsigned char salt[32],
			  const char *name, unsigned char key[32])
{
	return xf_hkdf(salt, 32, wrap, 32, name, strlen(name), key, 32);
}

int xfa_open_blob(int dir, const unsigned char wrap[32], const char *name, size_t max,
		     unsigned char **plain, size_t *size)
{
	int fd, rc = 6;
	unsigned char salt[32], key[32], nonce[12] = { 0 }, tag[16];
	unsigned char *p = NULL;
	struct stat st;
	size_t n = 0;
	*plain = NULL;
	*size = 0;
	fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return errno == ENOENT ? 5 : 7;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
	    (st.st_mode & 077) || st.st_nlink != 1 || st.st_size < 48 ||
	    (uint64_t)st.st_size > max + 48)
		goto out;
	n = (size_t)st.st_size - 48;
	p = malloc(n ? n : 1);
	if (!p) {
		rc = 7;
		goto out;
	}
	if (transfer(fd, 0, salt, 32) || transfer(fd, 0, p, n) || transfer(fd, 0, tag, 16) ||
	    encryption_key(wrap, salt, name, key) || xf_open(key, nonce, name, strlen(name), p, n, tag, p))
		goto out;
	*plain = p;
	*size = n;
	p = NULL;
	rc = 0;
out:
	if (p) {
		xf_wipe(p, n);
		free(p);
	}
	xf_wipe(key, sizeof(key));
	close(fd);
	return rc;
}

int xfa_save_blob(int dir, const unsigned char wrap[32], const char *name,
		     const unsigned char *plain, size_t n)
{
	unsigned char salt[32], key[32], nonce[12] = { 0 }, tag[16], *cipher;
	char tmp[35];
	int fd = -1, rc = 7;
	size_t i;
	cipher = malloc(n ? n : 1);
	if (!cipher)
		return 7;
	if (xf_random(salt, 32) || encryption_key(wrap, salt, name, key) ||
	    xf_seal(key, nonce, name, strlen(name), plain, n, cipher, tag))
		goto out;
	tmp[0] = 't';
	tmp[1] = '-';
	for (i = 0; i < 16; i++)
		snprintf(tmp + 2 + 2 * i, 3, "%02x", (unsigned)salt[i]);
	fd = openat(dir, tmp, O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600);
	if (fd < 0)
		goto out;
	if (!transfer(fd, 1, salt, 32) && !transfer(fd, 1, cipher, n) && !transfer(fd, 1, tag, 16) &&
	    !fsync(fd) && !renameat(dir, tmp, dir, name) && !fsync(dir))
		rc = 0;
	close(fd);
	unlinkat(dir, tmp, 0);
out:
	xf_wipe(key, 32);
	free(cipher);
	return rc;
}

static size_t encode(const struct xv_event *e, unsigned char *p)
{
	size_t plen = strlen(e->path), op = strlen(e->operation);
	size_t n = 68;
	set8(p, e->sequence);
	set8(p + 8, e->timestamp);
	set8(p + 16, e->epoch);
	memcpy(p + 24, e->share, 16);
	memcpy(p + 40, e->version, 16);
	set4(p + 56, e->changes);
	p[60] = e->recipients;
	p[61] = e->delegates;
	p[62] = (unsigned char)op;
	p[63] = 0;
	set4(p + 64, (uint32_t)plen);
	memcpy(p + n, e->operation, op);
	n += op;
	memcpy(p + n, e->path, plen);
	n += plen;
	memcpy(p + n, e->acl, e->recipients * 32);
	n += e->recipients * 32;
	memcpy(p + n, e->via, e->delegates * 32);
	n += e->delegates * 32;
	return n;
}
static int decode(const unsigned char *p, size_t n, struct xv_event *e)
{
	unsigned a, b, op, plen;
	if (n < 68)
		return 6;
	a = p[60];
	b = p[61];
	op = p[62];
	plen = get4(p + 64);
	if (p[63] || a > XV_ACL || b > XV_ACL || !op || op >= sizeof(e->operation) ||
	    !plen || plen >= XV_PATH || n != 68 + op + plen + (a + b) * 32 ||
	    memchr(p + 68, 0, op + plen))
		return 6;
	memset(e, 0, sizeof(*e));
	e->sequence = get8(p);
	e->timestamp = get8(p + 8);
	e->epoch = get8(p + 16);
	memcpy(e->share, p + 24, 16);
	memcpy(e->version, p + 40, 16);
	e->changes = get4(p + 56);
	e->recipients = a;
	e->delegates = b;
	p += 68;
	memcpy(e->operation, p, op);
	p += op;
	memcpy(e->path, p, plen);
	p += plen;
	memcpy(e->acl, p, a * 32);
	p += a * 32;
	memcpy(e->via, p, b * 32);
	return e->sequence && xfile_stored_path_ok(e->path) ? 0 : 6;
}

/* Read all records before invoking callbacks or appending a new event. */
static int load_window(int dir, const unsigned char wrap[32], struct window *w)
{
	size_t pos;
	unsigned i;
	int rc;
	memset(w, 0, sizeof(*w));
	rc = xfa_open_blob(dir, wrap, LOG, LOG_MAX, &w->bytes, &w->len);
	if (rc == 5)
		return 0;
	if (rc)
		return rc;
	if (w->len < 8 || memcmp(w->bytes, "XAL1", 4))
		return 6;
	w->count = get4(w->bytes + 4);
	if (!w->count || w->count > AUDIT_KEEP)
		return 6;
	for (i = 0, pos = 8; i < w->count; i++) {
		struct xv_event e;
		size_t n;
		if (w->len - pos < 4)
			return 6;
		n = get4(w->bytes + pos);
		if (n > w->len - pos - 4 || decode(w->bytes + pos + 4, n, &e) ||
		    (i && e.sequence != w->last + 1))
			return 6;
		if (!i)
			w->oldest_size = n + 4;
		w->last = e.sequence;
		w->last_pos = pos + 4;
		w->last_size = n;
		pos += 4 + n;
	}
	return pos == w->len ? 0 : 6;
}
static void release_window(struct window *w)
{
	if (w->bytes) {
		xf_wipe(w->bytes, w->len);
		free(w->bytes);
	}
}
int xfa_read(int dir, const unsigned char wrap[32], xv_event_cb fn, void *arg)
{
	struct window w;
	size_t pos;
	int rc = load_window(dir, wrap, &w);
	if (!rc && fn) {
		for (pos = 8; pos < w.len;) {
			struct xv_event e;
			size_t n = get4(w.bytes + pos);
			pos += 4;
			rc = decode(w.bytes + pos, n, &e);
			if (!rc)
				rc = fn(&e, arg);
			xf_wipe(&e, sizeof(e));
			if (rc)
				break;
			pos += n;
		}
	}
	release_window(&w);
	return rc;
}
int xfa_prepare(int dir, const unsigned char wrap[32], unsigned char mode,
		const unsigned char expected[32], struct xv_event *event)
{
	struct window w;
	struct stat st;
	unsigned char buf[EVENT_MAX + 37];
	int rc;
	time_t now;
	size_t n;
	if (!fstatat(dir, JOURNAL, &st, AT_SYMLINK_NOFOLLOW) || errno != ENOENT)
		return 7;
	rc = load_window(dir, wrap, &w);
	now = time(NULL);
	if (!rc && (w.last == UINT64_MAX || now < 0))
		rc = 7;
	if (!rc) {
		event->sequence = w.last + 1;
		event->timestamp = (uint64_t)now;
		memcpy(buf, "XAP1", 4);
		buf[4] = mode;
		memcpy(buf + 5, expected, 32);
		n = encode(event, buf + 37);
		rc = xfa_save_blob(dir, wrap, JOURNAL, buf, 37 + n);
		xf_wipe(buf, 37 + n);
	}
	release_window(&w);
	return rc;
}
static int append(int dir, const unsigned char wrap[32], const unsigned char *event, size_t n, uint64_t sequence)
{
	struct window w;
	unsigned char *data = NULL;
	size_t start, retained, end;
	int rc = load_window(dir, wrap, &w);
	if (rc)
		goto out;
	if (w.last == sequence) {
		rc = w.last_size == n && !memcmp(w.bytes + w.last_pos, event, n) ? 0 : 6;
		goto out;
	}
	if (w.last == UINT64_MAX || w.last + 1 != sequence) {
		rc = 6;
		goto out;
	}
	start = 8 + (w.count == AUDIT_KEEP ? w.oldest_size : 0);
	retained = w.count ? w.len - start : 0;
	end = 8 + retained + 4 + n;
	if (end > LOG_MAX || !(data = malloc(end))) {
		rc = 7;
		goto out;
	}
	memcpy(data, "XAL1", 4);
	set4(data + 4, w.count == AUDIT_KEEP ? w.count : w.count + 1);
	if (retained)
		memcpy(data + 8, w.bytes + start, retained);
	set4(data + 8 + retained, (uint32_t)n);
	memcpy(data + 12 + retained, event, n);
	rc = xfa_save_blob(dir, wrap, LOG, data, end);
	xf_wipe(data, end);
out:
	free(data);
	release_window(&w);
	return rc;
}
int xfa_recover(int dir, const unsigned char wrap[32], xfa_state probe, void *arg)
{
	struct xv_event e;
	unsigned char *p = NULL, actual[32];
	size_t n = 0;
	unsigned char mode;
	int present = 0, rc = xfa_open_blob(dir, wrap, JOURNAL, EVENT_MAX + 37, &p, &n);
	if (rc == 5)
		return 0;
	if (rc)
		return rc;
	if (n < 37 || memcmp(p, "XAP1", 4) || (p[4] != 'M' && p[4] != 'D' && p[4] != 'G') ||
	    decode(p + 37, n - 37, &e)) {
		rc = 6;
		goto out;
	}
	mode = p[4];
	rc = probe(arg, mode, &e, actual, &present);
	if (!rc && ((mode == 'M' && present && !memcmp(p + 5, actual, 32)) || (mode != 'M' && !present)))
		rc = append(dir, wrap, p + 37, n - 37, e.sequence);
	if (!rc && (unlinkat(dir, JOURNAL, 0) || fsync(dir)))
		rc = 7;
out:
	xf_wipe(p, n);
	free(p);
	xf_wipe(&e, sizeof(e));
	return rc;
}
