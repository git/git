/* SPDX-License-Identifier: GPL-2.0-only */
/* Optional scoped multicast discovery. Responses carry no identities. The
 * authenticated session, never a UDP advert, associates a route with a peer. */
#ifndef _DEFAULT_SOURCE
# define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
# define _POSIX_C_SOURCE 200809L
#endif
#include "xflan.h"
#include "xfinvite.h"
#include "xfrelay.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define DISC_GROUP "239.255.43.71"
#define DISC_PORT  42319
#define DISC_MAX   12
#define DISC_WIRE  20
static void addr4(struct sockaddr_in *a, struct in_addr ip, unsigned port)
{
	memset(a, 0, sizeof(*a));
	a->sin_family = AF_INET;
	a->sin_addr = ip;
	a->sin_port = htons((uint16_t)port);
}
static int interface_mask(struct in_addr ip, uint32_t *mask)
{
	struct ifaddrs *all = NULL, *i;
	int rc = -1;
	/* Loopback has a fixed mask and does not require interface enumeration,
	 * which can be prohibited in a restricted network namespace. */
	if ((ntohl(ip.s_addr) >> 24) == 127) {
		*mask = htonl(0xff000000U);
		return 0;
	}
	if (getifaddrs(&all))
		return -1;
	for (i = all; i; i = i->ifa_next) {
		struct sockaddr_in *a = (struct sockaddr_in *)i->ifa_addr;
		struct sockaddr_in *m = (struct sockaddr_in *)i->ifa_netmask;
		if (a && m && a->sin_family == AF_INET && ip.s_addr == a->sin_addr.s_addr) {
			*mask = m->sin_addr.s_addr;
			rc = 0;
			break;
		}
	}
	freeifaddrs(all);
	return rc;
}
/* Reject off-link and non-unicast addresses, including a reflected source. */
static int on_link(const struct sockaddr_in *src, struct in_addr ip, uint32_t mask)
{
	uint32_t host = ntohl(src->sin_addr.s_addr);
	return src->sin_family == AF_INET && host && host < 0xe0000000U &&
	       !((src->sin_addr.s_addr ^ ip.s_addr) & mask);
}
static int udp_fd(void)
{
	unsigned char ttl = 1;
	int unicast_ttl = 1, fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd >= 0 && (fcntl(fd, F_SETFD, FD_CLOEXEC) ||
			setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) ||
			setsockopt(fd, IPPROTO_IP, IP_TTL, &unicast_ttl, sizeof(unicast_ttl)))) {
		close(fd);
		return -1;
	}
	return fd;
}
static int multicast_open(const char *iface, unsigned short port)
{
	int one = 1, fd;
	struct ip_mreq membership;
	struct sockaddr_in bindaddr;
	struct in_addr any;
	uint32_t mask;
	if (inet_pton(AF_INET, iface, &membership.imr_interface) != 1 ||
	    interface_mask(membership.imr_interface, &mask))
		return -1;
	inet_pton(AF_INET, DISC_GROUP, &membership.imr_multiaddr);
	fd = udp_fd();
	if (fd < 0)
		return -1;
	any.s_addr = htonl(INADDR_ANY);
	addr4(&bindaddr, any, port);
#if defined(SO_REUSEPORT)
	if (setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one))) {
		close(fd);
		return -1;
	}
#endif
	if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) ||
	    bind(fd, (struct sockaddr *)&bindaddr, sizeof(bindaddr)) ||
	    setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership))) {
		close(fd);
		return -1;
	}
	return fd;
}
int xp_lan_open(const struct xp_profile *p)
{
	return multicast_open(p->discovery, DISC_PORT);
}
static void answer(int fd, const struct xp_profile *p)
{
	struct sockaddr_in src;
	struct in_addr ip;
	unsigned char msg[DISC_WIRE + 1];
	char host[XP_ENDPOINT], port[6];
	socklen_t len = sizeof(src);
	uint32_t mask;
	ssize_t n = recvfrom(fd, msg, sizeof(msg), 0, (struct sockaddr *)&src, &len);
	unsigned long value;
	if (n != DISC_WIRE || memcmp(msg, "XF\3Q", 4) || msg[18] || msg[19] ||
	    !src.sin_port || inet_pton(AF_INET, p->discovery, &ip) != 1 ||
	    interface_mask(ip, &mask) || !on_link(&src, ip, mask) ||
	    xp_endpoint(p->listen, host, sizeof(host), port) != 0)
		return;
	value = strtoul(port, NULL, 10);
	msg[3] = 'A';
	msg[18] = (unsigned char)(value >> 8);
	msg[19] = (unsigned char)value;
	(void)sendto(fd, msg, DISC_WIRE, 0, (struct sockaddr *)&src, len);
}
int xp_lan_accept(int fd, int discovery, const struct xp_profile *p)
{
	struct pollfd fds[2] = { { fd, POLLIN, 0 }, { discovery, POLLIN, 0 } };
	if (discovery < 0)
		return accept(fd, NULL, NULL);
	for (;;) {
		int n = poll(fds, 2, -1);
		if (n < 0)
			return -1;
		if (fds[0].revents & POLLIN)
			return accept(fd, NULL, NULL);
		if ((fds[0].revents | fds[1].revents) & (POLLERR | POLLHUP | POLLNVAL)) {
			errno = EIO;
			return -1;
		}
		if (fds[1].revents & POLLIN)
			answer(discovery, p);
	}
}
static long long milliseconds(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static size_t routes(const char *interface, char out[DISC_MAX][64])
{
	struct in_addr group, ip;
	struct sockaddr_in dst, src;
	unsigned char query[DISC_WIRE] = { 'X', 'F', 3, 'Q' }, reply[DISC_WIRE + 1];
	uint32_t mask;
	int fd;
	size_t count = 0;
	long long end;
	if (inet_pton(AF_INET, interface, &ip) != 1 || interface_mask(ip, &mask) ||
	    xf_random(query + 4, 14))
		return 0;
	fd = udp_fd();
	if (fd < 0)
		return 0;
	addr4(&src, ip, 0);
	inet_pton(AF_INET, DISC_GROUP, &group);
	addr4(&dst, group, DISC_PORT);
	if (bind(fd, (struct sockaddr *)&src, sizeof(src)) ||
	    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &ip, sizeof(ip)) ||
	    sendto(fd, query, sizeof(query), 0, (struct sockaddr *)&dst, sizeof(dst)) != DISC_WIRE)
		goto out;
	end = milliseconds() + 420;
	while (count < DISC_MAX) {
		struct pollfd pf = { fd, POLLIN, 0 };
		long long remaining = end - milliseconds();
		socklen_t len = sizeof(src);
		ssize_t n;
		unsigned port;
		size_t i;
		char addr[16], endpoint[64];
		if (remaining <= 0 || poll(&pf, 1, (int)remaining) <= 0)
			break;
		n = recvfrom(fd, reply, sizeof(reply), 0, (struct sockaddr *)&src, &len);
		if (n != DISC_WIRE || memcmp(reply, "XF\3A", 4) || memcmp(query + 4, reply + 4, 14) ||
		    ntohs(src.sin_port) != DISC_PORT || !on_link(&src, ip, mask) ||
		    !inet_ntop(AF_INET, &src.sin_addr, addr, sizeof(addr)))
			continue;
		port = ((unsigned)reply[18] << 8) | reply[19];
		if (!port)
			continue;
		snprintf(endpoint, sizeof(endpoint), "tcp:%s:%u", addr, port);
		for (i = 0; i < count; i++)
			if (!strcmp(out[i], endpoint))
				break;
		if (i == count) {
			memcpy(out[count], endpoint, strlen(endpoint) + 1);
			count++;
		}
	}
out:
	close(fd);
	return count;
}
void xp_lan_resolve(struct xp_profile *p, const unsigned char sk[32])
{
	char eps[DISC_MAX][64];
	size_t i, j, count;
	long long deadline;
	if (!p->discovery[0])
		return;
	for (i = 0; i < p->count; i++)
		if (!strcmp(p->nodes[i].endpoint, "lan:auto"))
			break;
	if (i == p->count)
		return;
	count = routes(p->discovery, eps);
	deadline = milliseconds() + 4500;
	for (; i < p->count && milliseconds() < deadline; i++) {
		if (strcmp(p->nodes[i].endpoint, "lan:auto"))
			continue;
		for (j = 0; j < count && milliseconds() < deadline; j++) {
			struct xp_session s;
			int fd = xp_socket_open(eps[j], 0), rc;
			struct timeval timeout = { 0, 500000 };
			if (fd < 0)
				continue;
			setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
			setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
			rc = xp_handshake(&s, fd, 1, sk, p->nodes[i].pub, p->workspace);
			xf_wipe(&s, sizeof(s));
			close(fd);
			if (!rc) {
				memcpy(p->nodes[i].endpoint, eps[j], strlen(eps[j]) + 1);
				break;
			}
		}
	}
}

/* An offer exists only for its foreground invitation window. Queries are
 * project-independent. A reply carries a nonce-bound public origin filter,
 * never a URL, file name, workspace ID or credential. A guessable origin
 * can be recognized by a LAN observer; it is not used for authentication. */
#define INV_DISC_PORT 42320
#define LABEL_AT 22
#define FILTER_AT (LABEL_AT + XP_ALIAS)
#define INV_PACKET (FILTER_AT + 32)

int xi_interface(const char *requested, char out[16])
{
	struct ifaddrs *all = NULL, *i;
	struct in_addr addr;
	uint32_t mask;
	if (requested) {
		if (inet_pton(AF_INET, requested, &addr) != 1 ||
		    !addr.s_addr || interface_mask(addr, &mask))
			return 2;
		return inet_ntop(AF_INET, &addr, out, 16) ? 0 : 2;
	}
	if (!getifaddrs(&all)) {
		for (i = all; i; i = i->ifa_next) {
			const struct sockaddr_in *a = (const struct sockaddr_in *)i->ifa_addr;
			if (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_MULTICAST) ||
			    (i->ifa_flags & IFF_LOOPBACK) || !a || a->sin_family != AF_INET)
				continue;
			if (inet_ntop(AF_INET, &a->sin_addr, out, 16)) {
				freeifaddrs(all);
				return 0;
			}
		}
		freeifaddrs(all);
	}
	memcpy(out, "127.0.0.1", sizeof("127.0.0.1"));
	return 0;
}

int xi_lan_open(const char *iface)
{
	return multicast_open(iface, INV_DISC_PORT);
}

int xi_alias_ok(const char alias[XP_ALIAS])
{
	size_t i;
	for (i = 0; i < XP_ALIAS && alias[i]; i++) {
		unsigned char c = (unsigned char)alias[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'))
			return 0;
	}
	return i > 0 && i < XP_ALIAS;
}

void xi_lan_answer(int fd, const char *iface, const unsigned char origin[32],
		   const char *name, unsigned port)
{
	unsigned char msg[INV_PACKET + 1], zero[INV_PACKET - 20] = { 0 };
	struct sockaddr_in src;
	struct in_addr ip;
	socklen_t len = sizeof(src);
	uint32_t mask;
	ssize_t n = recvfrom(fd, msg, sizeof(msg), 0, (struct sockaddr *)&src, &len);
	if (n != INV_PACKET || memcmp(msg, "XI4?", 4) ||
	    memcmp(msg + 20, zero, sizeof(zero)) || !src.sin_port ||
	    inet_pton(AF_INET, iface, &ip) != 1 || interface_mask(ip, &mask) ||
	    !on_link(&src, ip, mask))
		return;
	msg[3] = '!';
	msg[20] = (unsigned char)(port >> 8);
	msg[21] = (unsigned char)port;
	memcpy(msg + LABEL_AT, name, strlen(name));
	xf_hmac(origin, 32, msg, FILTER_AT, msg + FILTER_AT);
	(void)sendto(fd, msg, INV_PACKET, 0, (struct sockaddr *)&src, len);
}

static size_t invite_multicast(const char *requested, const unsigned char origin[32],
		   struct xi_candidate out[XI_MAX])
{
	struct sockaddr_in src, dst;
	struct in_addr group, ip;
	char iface[16];
	unsigned char query[INV_PACKET] = "XI4?", reply[INV_PACKET + 1], filter[32];
	uint32_t mask;
	int fd;
	long long end;
	size_t count = 0;
	if (xi_interface(requested, iface) || inet_pton(AF_INET, iface, &ip) != 1 ||
	    interface_mask(ip, &mask) || xf_random(query + 4, 16))
		return 0;
	fd = udp_fd();
	if (fd < 0)
		return 0;
	addr4(&src, ip, 0);
	inet_pton(AF_INET, DISC_GROUP, &group);
	addr4(&dst, group, INV_DISC_PORT);
	if (bind(fd, (struct sockaddr *)&src, sizeof(src)) ||
	    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &ip, sizeof(ip)) ||
	    sendto(fd, query, sizeof(query), 0, (struct sockaddr *)&dst, sizeof(dst)) != INV_PACKET)
		goto out;
	end = milliseconds() + 450;
	while (count < XI_MAX) {
		struct pollfd pf = { fd, POLLIN, 0 };
		long long remaining = end - milliseconds();
		socklen_t nsrc = sizeof(src);
		char host[16], ep[64];
		const char *label = (const char *)reply + LABEL_AT;
		unsigned port;
		size_t i;
		if (remaining <= 0 || poll(&pf, 1, (int)remaining) <= 0)
			break;
		if (recvfrom(fd, reply, sizeof(reply), 0, (struct sockaddr *)&src, &nsrc) != INV_PACKET ||
		    memcmp(reply, "XI4!", 4) || memcmp(reply + 4, query + 4, 16) ||
		    ntohs(src.sin_port) != INV_DISC_PORT || !on_link(&src, ip, mask) ||
		    !xi_alias_ok(label) || !inet_ntop(AF_INET, &src.sin_addr, host, sizeof(host)))
			continue;
		xf_hmac(origin, 32, reply, FILTER_AT, filter);
		port = ((unsigned)reply[20] << 8) | reply[21];
		if (!port || memcmp(filter, reply + FILTER_AT, 32))
			continue;
		snprintf(ep, sizeof(ep), "tcp:%s:%u", host, port);
		for (i = 0; i < count; i++)
			if (!strcmp(ep, out[i].endpoint))
				break;
		if (i == count) {
			memcpy(out[i].endpoint, ep, strlen(ep) + 1);
			memcpy(out[i].name, label, strlen(label) + 1);
			count++;
		}
	}
out:
	close(fd);
	return count;
}

/* A Docker-published loopback port survives host/VM multicast isolation.
 * Probe this ONE local endpoint. A live random challenge prevents replaying
 * a previous query to learn the offer name without knowing its origin. This
 * filter is public metadata; only a later interactive pairing can authorize. */
struct local_probe {
	unsigned char tag[4], server[16], client[16];
	char alias[XP_ALIAS];
};

static void probe_digest(const unsigned char origin[32], const struct local_probe *q,
			 unsigned char digest[32])
{
	xf_hmac(origin, 32, q, sizeof(*q), digest);
}

void xi_probe_reply(int fd, const unsigned char origin[32], const char *alias,
		    int64_t deadline)
{
	struct local_probe q = { .tag = { 'X', 'I', '4', 'Q' } };
	unsigned char proof[32], expected[32];
	if (xf_random(q.server, sizeof(q.server)) ||
	    xp_pair_io(fd, q.server, sizeof(q.server), 1, deadline) ||
	    xp_pair_io(fd, q.client, sizeof(q.client), 0, deadline) ||
	    xp_pair_io(fd, proof, sizeof(proof), 0, deadline))
		return;
	probe_digest(origin, &q, expected);
	if (memcmp(expected, proof, 32))
		return;
	q.tag[3] = 'A';
	memcpy(q.alias, alias, strlen(alias) + 1);
	probe_digest(origin, &q, proof);
	if (!xp_pair_io(fd, q.alias, sizeof(q.alias), 1, deadline))
		(void)xp_pair_io(fd, proof, sizeof(proof), 1, deadline);
}

static int open_loopback(unsigned short port, int64_t deadline)
{
	struct sockaddr_in sa;
	struct in_addr ip = { htonl(INADDR_LOOPBACK) };
	int fd, flags, error = 0;
	socklen_t len = sizeof(error);
	struct pollfd pf;
	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
#ifdef SO_NOSIGPIPE
	{
		int yes = 1;
		if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)))
			goto fail;
	}
#endif
	flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) ||
	    fcntl(fd, F_SETFD, FD_CLOEXEC))
		goto fail;
	addr4(&sa, ip, port);
	if (!connect(fd, (struct sockaddr *)&sa, sizeof(sa)))
		return fd;
	if (errno != EINPROGRESS)
		goto fail;
	pf.fd = fd;
	pf.events = POLLOUT;
	for (;;) {
		int64_t now = xp_monotonic_ms();
		int ready;
		if (now < 0 || now >= deadline)
			goto fail;
		ready = poll(&pf, 1, (int)(deadline - now));
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready > 0 && (pf.revents & POLLOUT) &&
		    !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) && !error)
			return fd;
		break;
	}
fail:
	close(fd);
	return -1;
}

static int probe_port(void)
{
	const char *v = getenv("XFILE_INVITE_LOCAL_PORT");
	unsigned long port = 0;
	if (!v)
		return XI_DEFAULT_INVITE_PORT;
	if (!*v || strlen(v) > 5)
		return 0;
	for (; *v; v++) {
		if (*v < '0' || *v > '9')
			return 0;
		port = port * 10 + (unsigned)(*v - '0');
	}
	return port <= 65535 ? (int)port : 0;
}

static size_t probe_loopback(const unsigned char origin[32], struct xi_candidate *out)
{
	struct local_probe q = { .tag = { 'X', 'I', '4', 'Q' } };
	unsigned char magic[4] = { 'X', 'I', '4', 'P' };
	unsigned char proof[32], expected[32];
	int port = probe_port(), fd;
	int64_t deadline = xp_monotonic_ms();
	size_t count = 0;
	if (!port || deadline < 0)
		return 0;
	deadline += 200;
	fd = open_loopback((unsigned short)port, deadline);
	if (fd < 0)
		return 0;
	if (xf_random(q.client, sizeof(q.client)) ||
	    xp_pair_io(fd, magic, sizeof(magic), 1, deadline) ||
	    xp_pair_io(fd, q.server, sizeof(q.server), 0, deadline))
		goto out;
	probe_digest(origin, &q, proof);
	if (xp_pair_io(fd, q.client, sizeof(q.client), 1, deadline) ||
	    xp_pair_io(fd, proof, sizeof(proof), 1, deadline) ||
	    xp_pair_io(fd, q.alias, sizeof(q.alias), 0, deadline) ||
	    xp_pair_io(fd, proof, sizeof(proof), 0, deadline) || !xi_alias_ok(q.alias))
		goto out;
	q.tag[3] = 'A';
	probe_digest(origin, &q, expected);
	if (memcmp(expected, proof, 32))
		goto out;
	memcpy(out->name, q.alias, strlen(q.alias) + 1);
	snprintf(out->endpoint, sizeof(out->endpoint), "tcp:127.0.0.1:%d", port);
	count = 1;
out:
	close(fd);
	return count;
}

size_t xi_discover(const char *iface, const unsigned char origin[32],
		   struct xi_candidate out[XI_MAX])
{
	size_t count = !iface || strcmp(iface, "none") ? invite_multicast(iface, origin, out) : 0;
	return count ? count : probe_loopback(origin, out);
}
