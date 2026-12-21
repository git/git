/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Active TCP allocations (RFC 6062). The control connection outlives
 * ConnectionBind. Each data lane has its own allocation. Require the
 * SHA-256 long-term credential mechanism of RFC 8489 on both sockets.
 */
#include "git-compat-util.h"
#include "xfile/transport/xfturn.h"
#include "xfile/transport/xfrnet.h"
#include "xfile/transport/xfrelay.h"
#include <arpa/inet.h>
#include <netdb.h>

/* In the first base64 sextet of the RFC 8489 nonce cookie. */
#define USERNAME_ANONYMITY 16

enum {
	ALLOCATE = 3, REFRESH = 4, CONNECT_PEER = 10, BIND_PEER = 11,
	USERNAME = 6, ERROR_CODE = 9, LIFETIME = 13, XOR_PEER = 18,
	REALM = 20, NONCE = 21, XOR_RELAYED = 22, REQUESTED_TRANSPORT = 25,
	INTEGRITY = 28, ALGORITHM = 29, USERHASH = 30, XOR_MAPPED = 32, CONNECTION_ID = 42,
	ALGORITHMS = 0x8002
};

struct allocation {
	int fd;
	int64_t renew_at;
	char user[128], realm[128];
	unsigned char key[32], nonce[512], algorithms[128], id[4];
	size_t nonce_len, algorithms_len;
};

struct message {
	unsigned char data[2048];
	size_t len;
};

static const unsigned char cookie[] = { 0x21, 0x12, 0xa4, 0x42 };

static void put_be16(unsigned char *p, unsigned value)
{
	p[0] = value >> 8;
	p[1] = value;
}

static int append_attr(struct message *m, unsigned type, const void *value, size_t n)
{
	size_t padded = (n + 3) & ~(size_t)3;
	unsigned char *p = m->data + m->len;

	if (m->len + 4 + padded > sizeof(m->data))
		return -1;
	put_be16(p, type);
	put_be16(p + 2, n);
	memcpy(p + 4, value, n);
	memset(p + 4 + n, 0, padded - n);
	m->len += 4 + padded;
	return 0;
}

static int nonce_flags(const unsigned char *nonce, size_t len)
{
	static const char alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

	const char *flags;

	if (len < 9 || memcmp(nonce, "obMatJos2", 9))
		return 0;
	if (len < 13)
		return -1;
	for (size_t i = 9; i < 13; i++)
		if (!nonce[i] || !strchr(alphabet, nonce[i]))
			return -1;
	flags = strchr(alphabet, nonce[9]);
	return (int)(flags - alphabet);
}

static int append_user(struct message *m, const struct allocation *a)
{
	if (nonce_flags(a->nonce, a->nonce_len) & USERNAME_ANONYMITY) {
		unsigned char digest[32];
		char name[256];
		int n = xsnprintf(name, sizeof(name), "%s:%s", a->user, a->realm);

		xf_sha256(name, n, digest);
		return append_attr(m, USERHASH, digest, sizeof(digest));
	}
	return append_attr(m, USERNAME, a->user, strlen(a->user));
}

static int sign_request(struct message *m, const struct allocation *a)
{
	static const unsigned char sha256[] = { 0, 2, 0, 0 };
	unsigned char tag[32];

	if (append_user(m, a) ||
	    append_attr(m, REALM, a->realm, strlen(a->realm)) ||
	    append_attr(m, NONCE, a->nonce, a->nonce_len) ||
	    append_attr(m, ALGORITHMS, a->algorithms, a->algorithms_len) ||
	    append_attr(m, ALGORITHM, sha256, sizeof(sha256)))
		return -1;
	put_be16(m->data + 2, m->len + 36 - 20);
	xf_hmac(a->key, 32, m->data, m->len, tag);
	return append_attr(m, INTEGRITY, tag, sizeof(tag));
}

static int has_sha256(const unsigned char *p, size_t len)
{
	int found = 0;

	while (len) {
		size_t n;

		if (len < 4)
			return 0;
		n = (get_be16(p + 2) + 3) & ~3U;
		if (n > len - 4)
			return 0;
		if (get_be16(p) == 2 && !n)
			found = 1;
		p += 4 + n;
		len -= 4 + n;
	}
	return found;
}

/* Do not consume routing attributes beyond MESSAGE-INTEGRITY-SHA256. */
static int response(struct allocation *a, struct message *m, int method, int challenge)
{
	const unsigned char *nonce = NULL, *algorithms = NULL;
	size_t nonce_len = 0, algorithms_len = 0;
	int realm = 0, error = 0;
	int relayed = 0, id = 0, authenticated = 0;
	uint32_t lifetime = 0;
	unsigned char tag[32];

	for (size_t i = 20; i < m->len; ) {
		const unsigned char *v = m->data + i + 4;
		unsigned type = get_be16(v - 4), n = get_be16(v - 2);
		size_t padded = (n + 3) & ~3U;

		if (padded > m->len - i - 4)
			return -1;
		switch (type) {
		case ERROR_CODE:
			if (!challenge || error++ || n < 4 || v[2] != 4 ||
			    v[3] != challenge - 400)
				return -1;
			break;
		case REALM:
			if (!challenge || realm++ || n != strlen(a->realm) ||
			    memcmp(v, a->realm, n))
				return -1;
			break;
		case NONCE:
			if (!challenge || nonce || !n || n > sizeof(a->nonce) ||
			    memchr(v, 0, n) || nonce_flags(v, n) < 0)
				return -1;
			nonce = v;
			nonce_len = n;
			break;
		case ALGORITHMS:
			if (!challenge || algorithms || n > sizeof(a->algorithms) ||
			    !has_sha256(v, n))
				return -1;
			algorithms = v;
			algorithms_len = n;
			break;
		case LIFETIME:
			if (challenge || (method != ALLOCATE && method != REFRESH) ||
			    lifetime || n != 4 || get_be32(v) < 60)
				return -1;
			lifetime = get_be32(v);
			break;
		case XOR_RELAYED:
			if (challenge || method != ALLOCATE || relayed++ || n != 8 || v[1] != 1)
				return -1;
			break;
		case XOR_MAPPED:
			if (challenge || method != ALLOCATE ||
			    !((n == 8 && v[1] == 1) || (n == 20 && v[1] == 2)))
				return -1;
			break;
		case CONNECTION_ID:
			if (challenge || method != CONNECT_PEER || id++ || n != 4)
				return -1;
			memcpy(a->id, v, 4);
			break;
		case INTEGRITY: {
			unsigned diff = 0;

			if (challenge == 401 || n != 32)
				return -1;
			put_be16(m->data + 2, i + 36 - 20);
			xf_hmac(a->key, 32, m->data, i, tag);
			for (size_t j = 0; j < sizeof(tag); j++)
				diff |= tag[j] ^ v[j];
			if (diff)
				return -1;
			authenticated = 1;
			break;
		}
		default:
			if (type < 0x8000)
				return -1;
		}
		if (authenticated)
			break;
		i += 4 + padded;
	}
	if (challenge) {
		if (!error || !realm || !nonce || !algorithms)
			return -1;
		/*
		 * RFC 8489 permits an unsigned stale-nonce response. It can
		 * only request a fresh transaction, never authorize a route
		 * or weaken the previous username protection.
		 */
		if (challenge == 438) {
			int previous = nonce_flags(a->nonce, a->nonce_len);
			int current = nonce_flags(nonce, nonce_len);

			if ((nonce_len == a->nonce_len && !memcmp(nonce, a->nonce, nonce_len)) ||
			    (previous & ~current & USERNAME_ANONYMITY))
				return -1;
		}
		memcpy(a->nonce, nonce, nonce_len);
		a->nonce_len = nonce_len;
		memcpy(a->algorithms, algorithms, algorithms_len);
		a->algorithms_len = algorithms_len;
		return challenge == 438 ? 1 : 0;
	}
	if (!authenticated || (method == CONNECT_PEER && !id) ||
	    (method == ALLOCATE && !relayed))
		return -1;
	if (method == ALLOCATE || method == REFRESH) {
		int64_t now = xp_monotonic_ms();

		if (!lifetime || now < 0)
			return -1;
		a->renew_at = now + (int64_t)lifetime * 500;
	}
	return 0;
}

static int transaction(struct allocation *a, int fd, int method, const unsigned char *peer,
		    int challenge, int64_t deadline)
{
	struct message m = { .len = 20 };
	unsigned char tx[16];
	int rc;
	static const unsigned char tcp[] = { 6, 0, 0, 0 };

	put_be16(m.data, method);
	memcpy(m.data + 4, cookie, 4);
	if (xf_random(m.data + 8, 12))
		return -1;
	memcpy(tx, m.data + 4, 16);
	if ((method == ALLOCATE && append_attr(&m, REQUESTED_TRANSPORT, tcp, 4)) ||
	    (method == CONNECT_PEER && append_attr(&m, XOR_PEER, peer, 8)) ||
	    (method == BIND_PEER && append_attr(&m, CONNECTION_ID, a->id, 4)) ||
	    (!challenge && sign_request(&m, a)))
		return -1;
	put_be16(m.data + 2, m.len - 20);
	rc = xp_pair_io(fd, m.data, m.len, 1, deadline);
	if (!rc)
		rc = xp_pair_io(fd, m.data, 20, 0, deadline);
	if (rc)
		return rc;
	if (memcmp(m.data + 4, tx, 16))
		return -1;
	if (get_be16(m.data) == (method | 0x110))
		challenge = challenge ? 401 : 438;
	else if (challenge || get_be16(m.data) != (method | 0x100))
		return -1;
	m.len = 20 + get_be16(m.data + 2);
	if (m.len > sizeof(m.data) || (m.len & 3))
		return -1;
	rc = xp_pair_io(fd, m.data + 20, m.len - 20, 0, deadline);
	return rc ? rc : response(a, &m, method, challenge);
}

static int exchange(struct allocation *a, int fd, int method, const unsigned char *peer,
		    int challenge, int64_t deadline)
{
	int rc = transaction(a, fd, method, peer, challenge, deadline);

	/* At most one stale-nonce retry, sharing the original deadline. */
	if (rc == 1)
		rc = transaction(a, fd, method, peer, 0, deadline);
	return rc;
}

static int renew(void *lease)
{
	struct allocation *a = lease;
	int64_t now = xp_monotonic_ms();

	if (now < 0)
		return -1;
	if (now < a->renew_at)
		return 0;
	return exchange(a, a->fd, REFRESH, NULL, 0, now + 5000);
}

void xt_release(void *lease)
{
	struct allocation *a = lease;

	if (!a)
		return;
	if (a->fd >= 0)
		close(a->fd);
	xf_wipe(a, sizeof(*a));
	free(a);
}

/* The second socket must reach the very same server, even when DNS
 * returned a pool of addresses. Never resolve the peer at the relay. */
static int data_socket(int control)
{
	struct sockaddr_storage address;
	socklen_t len = sizeof(address);
	char host[128], port[6], endpoint[160];

	if (getpeername(control, (struct sockaddr *)&address, &len) ||
	    getnameinfo((struct sockaddr *)&address, len, host, sizeof(host),
			port, sizeof(port), NI_NUMERICHOST | NI_NUMERICSERV))
		return -1;
	xsnprintf(endpoint, sizeof(endpoint),
		  address.ss_family == AF_INET ? "tcp:%s:%s" : "tcp:[%s]:%s", host, port);
	return xp_socket_open(endpoint, 0);
}

int xt_session(struct xp_session *s, const struct xp_profile *p,
	       const struct xp_node *node, const struct xp_device_key *sk)
{
	char endpoint[XP_ENDPOINT + 4], host[256], port[6];
	unsigned char peer[8] = { 0, 1 };
	struct allocation *a;
	int64_t now = xp_monotonic_ms(), end = now + 15000;
	int fd = -1, rc = 5;

	if (now < 0 || xp_endpoint(node->endpoint, host, sizeof(host), port) ||
	    inet_pton(AF_INET, host, peer + 4) != 1 ||
	    !peer[4] || peer[4] >= 224)
		return 5;
	put_be16(peer + 2, strtoul(port, NULL, 10) ^ get_be16(cookie));
	for (size_t i = 0; i < 4; i++)
		peer[i + 4] ^= cookie[i];
	CALLOC_ARRAY(a, 1);
	a->fd = -1;
	if (xp_turn_key(p->turn, a->user, a->realm, a->key)) {
		error("XFile requires private TURN credentials for the configured server");
		rc = 4;
		goto fail;
	}
	xsnprintf(endpoint, sizeof(endpoint), "tcp:%s", p->turn);
	a->fd = xp_socket_open(endpoint, 0);
	if (a->fd < 0 ||
	    exchange(a, a->fd, ALLOCATE, NULL, 1, end) ||
	    exchange(a, a->fd, ALLOCATE, NULL, 0, end) ||
	    exchange(a, a->fd, CONNECT_PEER, peer, 0, end))
		goto fail;
	fd = data_socket(a->fd);
	if (fd < 0 || exchange(a, fd, BIND_PEER, NULL, 0, end))
		goto fail;
	rc = xp_device_handshake(s, fd, 1, sk, node->pub, p->workspace, 0);
	if (rc)
		goto fail;
	s->lease = a;
	s->renew = renew;
	return 0;
fail:
	if (fd >= 0)
		close(fd);
	xt_release(a);
	return rc;
}
