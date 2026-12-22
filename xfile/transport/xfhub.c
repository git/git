/* SPDX-License-Identifier: GPL-2.0-only */
/* Project rendezvous and two-outbound stream routing. All control records
 * travel inside a coordinator-pinned, domain-separated Noise session.
 * Once matched, the relay only copies bytes. Endpoints establish a second
 * authenticated session before granting access to application data. */
#ifndef _POSIX_C_SOURCE
# define _POSIX_C_SOURCE 200809L
#endif
#include "xfile/transport/xfhub.h"
#include "xfile/identity/device-key.h"
#include "xfile/transport/xflan.h"
#include "xfile/transport/xfrelay.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#ifndef NO_PTHREADS
#include <pthread.h>
#endif

#define CONTROL_MS 8000
#define LEASE_MS 45000
#define ADDRESS_LEN 64
#define PREFIX_LEN 36 /* "XH5", verb, 32-byte admission credential */
#define NODE_LEN (XP_ALIAS + 32 + 2 + 2 * ADDRESS_LEN)
#define MAX_REPLY (1 + XP_MAX_PEERS * NODE_LEN)
#define OFFER_LEN (XP_ALIAS + 2 + ADDRESS_LEN)

void xh_admission(const unsigned char group_token[32], unsigned char verifier[32])
{
	static const char label[] = "git-xfile/5 coordinator admission";
	xf_hmac(group_token, 32, label, sizeof(label) - 1, verifier);
}

static int hub_handshake(struct xp_session *s, int fd, int initiator,
			 const struct xp_device_key *secret, const unsigned char pub[32],
			 const unsigned char workspace[16])
{
	static const char label[] = "git-xfile/5 rendezvous control";
	unsigned char context[32];
	int64_t now = xp_monotonic_ms();
	if (now < 0)
		return 6;
	xf_hmac(workspace, 16, label, sizeof(label) - 1, context);
	return xp_device_handshake(s, fd, initiator, secret, pub, context, now + CONTROL_MS);
}

static int socket_ip(int fd, int peer, char out[ADDRESS_LEN])
{
	struct sockaddr_storage storage;
	struct sockaddr *sa = (struct sockaddr *)&storage;
	socklen_t len = sizeof(storage);
	const void *addr;
	if (peer ? getpeername(fd, sa, &len) : getsockname(fd, sa, &len))
		return -1;
	if (sa->sa_family == AF_INET)
		addr = &((struct sockaddr_in *)sa)->sin_addr;
	else if (sa->sa_family == AF_INET6)
		addr = &((struct sockaddr_in6 *)sa)->sin6_addr;
	else
		return -1;
	return inet_ntop(sa->sa_family, addr, out, ADDRESS_LEN) ? 0 : -1;
}

/* Do not advertise arbitrary names, public service addresses or link-local
 * addresses with host-specific IPv6 zone numbers as local candidates. */
static int private_ip(const char *ip)
{
	unsigned char raw[16];
	if (inet_pton(AF_INET, ip, raw) == 1)
		return raw[0] == 10 || raw[0] == 127 ||
			(raw[0] == 172 && (raw[1] & 0xf0) == 16) ||
			(raw[0] == 192 && raw[1] == 168);
	if (inet_pton(AF_INET6, ip, raw) == 1)
		return (raw[0] & 0xfe) == 0xfc ||
			!memcmp(raw, &in6addr_loopback, sizeof(raw));
	return 0;
}

static int unpack_node(struct xh_node *node, const unsigned char *src)
{
	unsigned char address[16];
	memcpy(node->name, src, XP_ALIAS);
	memcpy(node->pub, src + XP_ALIAS, 32);
	src += XP_ALIAS + 32;
	node->port = ((uint16_t)src[0] << 8) | src[1];
	memcpy(node->address, src + 2, ADDRESS_LEN);
	memcpy(node->local, src + 2 + ADDRESS_LEN, ADDRESS_LEN);
	if (!xi_alias_ok(node->name) ||
	    !memchr(node->address, 0, ADDRESS_LEN) || !memchr(node->local, 0, ADDRESS_LEN))
		return -1;
	if (node->local[0] && !private_ip(node->local))
		return -1;
	return inet_pton(AF_INET, node->address, address) == 1 ||
		inet_pton(AF_INET6, node->address, address) == 1 ? 0 : -1;
}

/* One authenticated operation per socket. Do not transmit a credential
 * until the server pin and project-specific handshake have been verified. */
static int request(const struct xh_config *c, unsigned char op, const char *name,
		   uint16_t port, const unsigned char *target, struct xh_node *out,
		   size_t *count, int *stream)
{
	struct xp_session s = { 0 };
	struct xp_device_key *secret;
	unsigned char wire[PREFIX_LEN + OFFER_LEN] = { 'X', 'H', '5' };
	unsigned char reply[MAX_REPLY];
	size_t len = PREFIX_LEN, n, i;
	int fd = -1, rc = 4;
	if (xp_device_open(&secret) || strncmp(c->endpoint, "tcp:", 4))
		goto done;
	fd = xp_socket_open(c->endpoint, 0);
	rc = 5;
	if (fd < 0)
		goto done;
	rc = 6;
	if (hub_handshake(&s, fd, 1, secret, c->server, c->workspace))
		goto done;
	wire[3] = op;
	xh_admission(c->token, wire + 4);
	if (op == 'O' || op == 'S') {
		char *local = (char *)wire + len + XP_ALIAS + 2;
		if (!name || !xi_alias_ok(name))
			goto done;
		memcpy(wire + len, name, strlen(name));
		len += XP_ALIAS;
		if (op == 'O') {
			wire[len++] = (unsigned char)(port >> 8);
			wire[len++] = (unsigned char)port;
			if (port && (socket_ip(fd, 0, local) || !private_ip(local)))
				local[0] = 0;
			len += ADDRESS_LEN;
		}
	} else if (op == 'D') {
		memcpy(wire + len, target, 32);
		len += 32;
	}
	if (xp_send(&s, wire, len))
		goto done;
	if (op == 'O')
		s.deadline_ms += LEASE_MS;
	if (xp_recv(&s, reply, sizeof(reply), &n) || !n)
		goto done;
	if (reply[0]) {
		rc = n == 1 && reply[0] <= 8 ? reply[0] : 6;
		goto done;
	}
	if (op == 'L') {
		if ((n - 1) % NODE_LEN)
			goto done;
		for (i = 0; i < (n - 1) / NODE_LEN; i++)
			if (unpack_node(out + i, reply + 1 + i * NODE_LEN))
				goto done;
		*count = i;
	} else {
		if (n != 1)
			goto done;
		if (stream) {
			*stream = fd;
			fd = -1;
		}
	}
	rc = 0;
done:
	if (fd >= 0)
		close(fd);
	xp_device_close(secret);
	xf_wipe(wire, sizeof(wire));
	xf_wipe(&s, sizeof(s));
	return rc;
}

int xh_list(const struct xh_config *c, struct xh_node out[XP_MAX_PEERS], size_t *count)
{
	*count = 0;
	return request(c, 'L', NULL, 0, NULL, out, count, NULL);
}

int xh_online(const struct xh_config *c, const char *name)
{
	return request(c, 'S', name, 0, NULL, NULL, NULL, NULL);
}

int xh_offer(const struct xh_config *c, const char *name, uint16_t port)
{
	int fd = -1;
	request(c, 'O', name, c->relay_only ? 0 : port, NULL, NULL, NULL, &fd);
	return fd;
}

int xh_dial(const struct xh_config *c, const unsigned char target[32])
{
	int fd = -1;
	request(c, 'D', NULL, 0, target, NULL, NULL, &fd);
	return fd;
}

#ifndef NO_PTHREADS
#define HUB_SLOTS (XP_MAX_PEERS * 4)
#define HUB_WORKERS 48
#define HUB_STREAMS 32 /* Leave capacity for registration and inventory. */
#define DEVICE_SLOTS 8

struct lease {
	enum { VACANT, OFFERED, MATCHED } state;
	int64_t expires;
	struct xp_session publisher;
	struct xh_node node;
};

struct hub;
struct worker {
	struct hub *hub;
	int busy;
	int fd; /* ownership transfers to a lease on a successful offer */
};

struct hub {
	const struct xp_device_key *secret;
	const unsigned char *verifier, *workspace;
	pthread_mutex_t lock;
	pthread_cond_t drained;
	struct lease leases[HUB_SLOTS];
	struct worker workers[HUB_WORKERS];
	int stopping;
};

/* Caller holds the lock. A stale or disconnected offer cannot be listed or
 * matched. A live publisher using a stream remains listable until it closes. */
static void reap(struct hub *h)
{
	int64_t now = xp_monotonic_ms();
	size_t i;
	for (i = 0; i < HUB_SLOTS; i++) {
		struct lease *l = h->leases + i;
		struct pollfd p;
		if (l->state != OFFERED)
			continue;
		p = (struct pollfd){ l->publisher.fd, POLLIN, 0 };
		if (now >= 0 && now < l->expires && poll(&p, 1, 0) <= 0)
			continue;
		close(l->publisher.fd);
		xf_wipe(l, sizeof(*l));
	}
}

static int admit(const unsigned char a[32], const unsigned char b[32])
{
	unsigned char diff = 0;
	size_t i;
	for (i = 0; i < 32; i++)
		diff |= a[i] ^ b[i];
	return !diff;
}

static size_t list_sources(struct hub *h, const struct xp_session *s, unsigned char *out)
{
	char observed[ADDRESS_LEN];
	size_t i, count = 0;
	if (socket_ip(s->fd, 1, observed)) {
		out[0] = 7;
		return 1;
	}
	pthread_mutex_lock(&h->lock);
	reap(h);
	for (i = 0; i < HUB_SLOTS && count < XP_MAX_PEERS; i++) {
		const struct lease *l = h->leases + i;
		const struct xh_node *node = &l->node;
		unsigned char *p = out + 1;
		size_t j;
		if (l->state == VACANT || !memcmp(node->pub, s->remote, 32))
			continue;
		for (j = 0; j < count; j++, p += NODE_LEN)
			if (!memcmp(p + XP_ALIAS, node->pub, 32))
				break;
		if (j != count)
			continue;
		memcpy(p, node->name, XP_ALIAS);
		memcpy(p + XP_ALIAS, node->pub, 32);
		p += XP_ALIAS + 32;
		p[0] = (unsigned char)(node->port >> 8);
		p[1] = (unsigned char)node->port;
		memcpy(p + 2, node->address, ADDRESS_LEN);
		memset(p + 2 + ADDRESS_LEN, 0, ADDRESS_LEN);
		if (!strcmp(node->address, observed))
			memcpy(p + 2 + ADDRESS_LEN, node->local, ADDRESS_LEN);
		count++;
	}
	pthread_mutex_unlock(&h->lock);
	out[0] = 0;
	return 1 + count * NODE_LEN;
}

static int online(struct hub *h, const unsigned char pub[32], const char *name)
{
	size_t i;
	int rc = 5;
	if (!xi_alias_ok(name))
		return 6;
	pthread_mutex_lock(&h->lock);
	reap(h);
	for (i = 0; i < HUB_SLOTS; i++) {
		const struct lease *l = h->leases + i;
		if (l->state != VACANT && !memcmp(l->node.pub, pub, 32) &&
		    !strcmp(l->node.name, name)) {
			rc = 0;
			break;
		}
	}
	pthread_mutex_unlock(&h->lock);
	return rc;
}

static int save_offer(struct worker *w, const struct xp_session *s, const unsigned char *data)
{
	struct hub *h = w->hub;
	struct lease *vacant = NULL;
	struct xh_node node = { 0 };
	const char *name = (const char *)data;
	const char *local = (const char *)data + XP_ALIAS + 2;
	size_t i, used = 0, distinct = 0;
	int rc = 5;
	if (!xi_alias_ok(name) || !memchr(local, 0, ADDRESS_LEN) ||
	    (*local && !private_ip(local)) || socket_ip(s->fd, 1, node.address))
		return 6;
	memcpy(node.name, name, strlen(name));
	memcpy(node.local, local, strlen(local));
	memcpy(node.pub, s->remote, 32);
	node.port = ((uint16_t)data[XP_ALIAS] << 8) | data[XP_ALIAS + 1];
	pthread_mutex_lock(&h->lock);
	reap(h);
	for (i = 0; i < HUB_SLOTS; i++) {
		struct lease *l = h->leases + i;
		size_t j;
		if (l->state == VACANT) {
			if (!vacant)
				vacant = l;
			continue;
		}
		if (!memcmp(l->node.pub, node.pub, 32)) {
			/* Identity, not a user-controlled label, names a publisher. */
			if (strcmp(node.name, l->node.name))
				goto out;
			if (l->state == OFFERED)
				used++;
			continue;
		}
		for (j = 0; j < i; j++)
			if (h->leases[j].state != VACANT &&
			    !memcmp(h->leases[j].node.pub, l->node.pub, 32))
				break;
		if (j == i)
			distinct++;
	}
	if (h->stopping || !vacant || used >= DEVICE_SLOTS || distinct >= XP_MAX_PEERS)
		goto out;
	vacant->state = OFFERED;
	vacant->node = node;
	vacant->publisher = *s;
	vacant->expires = xp_monotonic_ms() + LEASE_MS;
	w->fd = -1;
	rc = 0;
out:
	pthread_mutex_unlock(&h->lock);
	return rc;
}

/* The publisher replenishes its offer after matching a connection. Allow a
 * short scheduling gap between the first stream and parallel data streams. */
static struct lease *claim(struct hub *h, const unsigned char target[32])
{
	int64_t end = xp_monotonic_ms() + 1500;
	for (;;) {
		struct lease *offer = NULL;
		size_t i, active = 0, global_active = 0;
		pthread_mutex_lock(&h->lock);
		reap(h);
		for (i = 0; i < HUB_SLOTS; i++) {
			struct lease *l = h->leases + i;
			if (l->state == MATCHED)
				global_active++;
			if (l->state == VACANT || memcmp(l->node.pub, target, 32))
				continue;
			if (l->state == MATCHED)
				active++;
			else if (!offer)
				offer = l;
		}
		if (h->stopping || active >= DEVICE_SLOTS || global_active >= HUB_STREAMS)
			offer = NULL;
		if (offer)
			offer->state = MATCHED;
		pthread_mutex_unlock(&h->lock);
		if (offer || !active || active >= DEVICE_SLOTS || global_active >= HUB_STREAMS ||
		    xp_monotonic_ms() >= end)
			return offer;
		poll(NULL, 0, 25);
	}
}

static void connect_offer(struct hub *h, struct xp_session *s, const unsigned char target[32])
{
	unsigned char status = 0;
	struct lease *l = NULL;
	if (memcmp(s->remote, target, 32))
		l = claim(h, target);
	if (!l) {
		status = 5;
		xp_send(s, &status, 1);
		return;
	}
	l->publisher.deadline_ms = xp_monotonic_ms() + CONTROL_MS;
	if (!xp_send(&l->publisher, &status, 1) && !xp_send(s, &status, 1)) {
		int pair[2] = { l->publisher.fd, s->fd };
		xp_relay_pump(pair);
	}
	pthread_mutex_lock(&h->lock);
	close(l->publisher.fd);
	xf_wipe(l, sizeof(*l));
	pthread_mutex_unlock(&h->lock);
}

static void *handle(void *data)
{
	struct worker *w = data;
	struct hub *h = w->hub;
	struct xp_session s = { 0 };
	unsigned char buf[MAX_REPLY], status = 6;
	size_t n;
	if (hub_handshake(&s, w->fd, 0, h->secret, NULL, h->workspace) ||
	    xp_recv(&s, buf, PREFIX_LEN + OFFER_LEN, &n) ||
	    n < PREFIX_LEN || memcmp(buf, "XH5", 3))
		goto out;
	if (!admit(buf + 4, h->verifier)) {
		status = 4;
		xp_send(&s, &status, 1);
		goto out;
	}
	switch (buf[3]) {
	case 'L':
		if (n == PREFIX_LEN) {
			n = list_sources(h, &s, buf);
			xp_send(&s, buf, n);
			goto out;
		}
		break;
	case 'S':
		if (n == PREFIX_LEN + XP_ALIAS)
			status = (unsigned char)online(h, s.remote, (const char *)buf + PREFIX_LEN);
		break;
	case 'O':
		if (n == PREFIX_LEN + OFFER_LEN) {
			status = (unsigned char)save_offer(w, &s, buf + PREFIX_LEN);
			if (!status)
				goto out;
		}
		break;
	case 'D':
		if (n == PREFIX_LEN + 32) {
			connect_offer(h, &s, buf + PREFIX_LEN);
			goto out;
		}
		break;
	}
	xp_send(&s, &status, 1);
out:
	xf_wipe(buf, sizeof(buf));
	xf_wipe(&s, sizeof(s));
	pthread_mutex_lock(&h->lock);
	if (w->fd >= 0)
		close(w->fd);
	w->busy = 0;
	pthread_cond_signal(&h->drained);
	pthread_mutex_unlock(&h->lock);
	return NULL;
}

/* Bound both pre-authentication handshake workers and checked-in slots.
 * The accept loop stays responsive while a slow connection handshakes. */
static void dispatch(struct hub *h, int fd, const pthread_attr_t *attr)
{
	size_t i;
	pthread_t thread;
#if defined(SO_NOSIGPIPE)
	int one = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one))) {
		close(fd);
		return;
	}
#endif
	if (fcntl(fd, F_SETFD, FD_CLOEXEC)) {
		close(fd);
		return;
	}
	pthread_mutex_lock(&h->lock);
	for (i = 0; i < HUB_WORKERS; i++) {
		struct worker *w = h->workers + i;
		if (w->busy)
			continue;
		w->hub = h;
		w->fd = fd;
		w->busy = 1;
		if (pthread_create(&thread, attr, handle, w)) {
			w->busy = 0;
			close(fd);
		}
		break;
	}
	if (i == HUB_WORKERS)
		close(fd);
	pthread_mutex_unlock(&h->lock);
}

static void stop(struct hub *h)
{
	size_t i;
	pthread_mutex_lock(&h->lock);
	h->stopping = 1;
	for (i = 0; i < HUB_WORKERS; i++)
		if (h->workers[i].busy && h->workers[i].fd >= 0)
			shutdown(h->workers[i].fd, SHUT_RDWR);
	for (i = 0; i < HUB_SLOTS; i++) {
		struct lease *l = h->leases + i;
		if (l->state == MATCHED)
			shutdown(l->publisher.fd, SHUT_RDWR);
		else if (l->state == OFFERED) {
			close(l->publisher.fd);
			xf_wipe(l, sizeof(*l));
		}
	}
	for (;;) {
		for (i = 0; i < HUB_WORKERS && !h->workers[i].busy; i++)
			;
		if (i == HUB_WORKERS)
			break;
		pthread_cond_wait(&h->drained, &h->lock);
	}
	pthread_mutex_unlock(&h->lock);
}
#endif

int xh_run(const char *listen, const struct xp_device_key *server_secret,
	   const unsigned char verifier[32], const unsigned char workspace[16])
{
#ifndef NO_PTHREADS
	struct hub h = {
		.secret = server_secret, .verifier = verifier, .workspace = workspace,
	};
	pthread_attr_t attr;
	int fd, rc = 7;
	if (!listen || strncmp(listen, "tcp:", 4))
		return 2;
	fd = xp_socket_open(listen, 1);
	if (fd < 0)
		return 5;
	if (pthread_mutex_init(&h.lock, NULL))
		goto close_listener;
	if (pthread_cond_init(&h.drained, NULL))
		goto destroy_lock;
	if (pthread_attr_init(&attr))
		goto destroy_drained;
	if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED))
		goto destroy_attr;
	for (;;) {
		struct pollfd p = { fd, POLLIN, 0 };
		int ready = poll(&p, 1, 1000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0 || (p.revents & (POLLERR | POLLNVAL | POLLHUP)))
			break;
		pthread_mutex_lock(&h.lock);
		reap(&h);
		pthread_mutex_unlock(&h.lock);
		if (ready) {
			int client = accept(fd, NULL, NULL);
			if (client >= 0)
				dispatch(&h, client, &attr);
			else if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
				poll(NULL, 0, 100);
		}
	}
	stop(&h);
destroy_attr:
	pthread_attr_destroy(&attr);
destroy_drained:
	pthread_cond_destroy(&h.drained);
destroy_lock:
	pthread_mutex_destroy(&h.lock);
close_listener:
	close(fd);
	xf_wipe(&h, sizeof(h));
	return rc;
#else
	(void)listen;
	(void)server_secret;
	(void)verifier;
	(void)workspace;
	return 2;
#endif
}
