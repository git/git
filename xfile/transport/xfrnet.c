/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "xfile/transport/xfrnet.h"
#include "xfile/identity/device-key.h"
#include "xfile/transport/xflink-transport.h"
#include "xfile/transport/xfrelay.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const unsigned char cookie[4] = { 0x21, 0x12, 0xa4, 0x42 };

static uint16_t read16(const unsigned char *p)
{
	return ((uint16_t)p[0] << 8) | p[1];
}

/* Only a success response to this transaction from the connected UDP
 * endpoint counts. The XOR-MAPPED port belongs to UDP; never publish it
 * as the TCP listener port. */
static int mapped(const unsigned char *msg, size_t n,
		  const unsigned char tx[20], char ip[64])
{
	char result[64] = { 0 };
	if (n < 20 || read16(msg) != 0x0101 || read16(msg + 2) != n - 20 ||
	    ((n - 20) & 3) || memcmp(msg + 4, tx + 4, 16))
		return -1;
	for (size_t pos = 20; pos < n;) {
		const unsigned char *attr = msg + pos;
		unsigned char decoded[16];
		size_t len, padded, addrlen;
		int family;
		if (n - pos < 4)
			return -1;
		len = read16(attr + 2);
		padded = (len + 3) & ~(size_t)3;
		if (padded > n - pos - 4)
			return -1;
		pos += 4 + padded;
		if (read16(attr) != 0x0020)
			continue;
		if (*result || len < 4 || attr[4] != 0 || (attr[5] != 1 && attr[5] != 2))
			return -1;
		family = attr[5] == 1 ? AF_INET : AF_INET6;
		addrlen = family == AF_INET ? 4 : 16;
		if (len != 4 + addrlen)
			return -1;
		for (size_t i = 0; i < addrlen; i++)
			decoded[i] = attr[8 + i] ^ tx[4 + i];
		if (!inet_ntop(family, decoded, result, sizeof(result)))
			return -1;
	}
	if (!*result)
		return -1;
	memcpy(ip, result, sizeof(result));
	return 0;
}

static void discover(struct xg_route *r, const char *stun)
{
	char endpoint[512], host[256], service[6], local[64];
	unsigned char tx[20] = { 0, 1 }, reply[1536];
	struct addrinfo hints = { 0 }, *list;
	int64_t end;
	/* Address observation discloses our IP. Require an explicit server. */
	if (!stun || !*stun || !strcmp(stun, "off"))
		return;
	if (snprintf(endpoint, sizeof(endpoint), "tcp:%s", stun) >= (int)sizeof(endpoint) ||
	    xp_endpoint(endpoint, host, sizeof(host), service) != 0)
		return;
	memcpy(tx + 4, cookie, sizeof(cookie));
	if (xf_random(tx + 8, 12))
		return;
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	hints.ai_flags = AI_NUMERICSERV;
	if (getaddrinfo(host, service, &hints, &list))
		return;
	end = xp_monotonic_ms() + 1800;
	for (struct addrinfo *ai = list; ai && !r->wan[0]; ai = ai->ai_next) {
		struct sockaddr_storage ss;
		socklen_t size = sizeof(ss);
		int fd = socket(ai->ai_family, SOCK_DGRAM, 0);
		if (fd < 0)
			continue;
		if (fcntl(fd, F_SETFD, FD_CLOEXEC) || connect(fd, ai->ai_addr, ai->ai_addrlen))
			goto next;
		if (!getsockname(fd, (struct sockaddr *)&ss, &size) &&
		    !getnameinfo((struct sockaddr *)&ss, size, local, sizeof(local), NULL, 0, NI_NUMERICHOST) &&
		    strcmp(local, "127.0.0.1") && strcmp(local, "::1") && !strchr(local, '%'))
			memcpy(r->lan, local, strlen(local) + 1);
		for (int i = 0; i < 2 && !r->wan[0]; i++) {
			struct pollfd p = { fd, POLLIN, 0 };
			int64_t left = end - xp_monotonic_ms();
			ssize_t n;
			if (left <= 0 || send(fd, tx, sizeof(tx), 0) != sizeof(tx))
				break;
			if (poll(&p, 1, left > 450 ? 450 : (int)left) <= 0 || !(p.revents & POLLIN))
				continue;
			n = recv(fd, reply, sizeof(reply), 0);
			if (n > 0 && (size_t)n < sizeof(reply))
				mapped(reply, (size_t)n, tx, r->wan);
		}
next:
		close(fd);
	}
	freeaddrinfo(list);
}

static void local_address(char out[64])
{
	struct ifaddrs *list;
	int score = 0;
	if (getifaddrs(&list))
		return;
	for (struct ifaddrs *it = list; it; it = it->ifa_next) {
		const struct sockaddr *sa = it->ifa_addr;
		char candidate[64];
		socklen_t size;
		int rank;
		if (!sa || !(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK))
			continue;
		if (sa->sa_family == AF_INET) {
			size = sizeof(struct sockaddr_in);
			rank = 2;
		} else if (sa->sa_family == AF_INET6) {
			const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)sa;
			if (IN6_IS_ADDR_LINKLOCAL(&v6->sin6_addr))
				continue;
			size = sizeof(*v6);
			rank = 1;
		} else {
			continue;
		}
		if (rank > score && !getnameinfo(sa, size, candidate, sizeof(candidate),
						NULL, 0, NI_NUMERICHOST)) {
			memcpy(out, candidate, strlen(candidate) + 1);
			score = rank;
		}
	}
	freeifaddrs(list);
}

int xn_listen_like(struct xg_route *route, const struct xg_route *observation)
{
	int fd;
	if (observation)
		*route = *observation;
	else
		memset(route, 0, sizeof(*route));
	route->port = 0;
	fd = xp_link_listen(&route->port);
	if (fd < 0)
		return -1;
	if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
		close(fd);
		route->port = 0;
		return -1;
	}
	return fd;
}

int xn_open(struct xg_route *route, const char *stun)
{
	int fd = xn_listen_like(route, NULL);
	if (fd < 0)
		return -1;
	local_address(route->lan);
	if (!route->lan[0])
		memcpy(route->lan, "127.0.0.1", sizeof("127.0.0.1"));
	discover(route, stun);
	return fd;
}

/* Contact numeric, non-multicast candidates at unprivileged ports only.
 * Peers authenticate the stream before any inventory or file operation. */
int xn_dial(const char *address, uint16_t port)
{
	struct in_addr ipv4;
	struct in6_addr ipv6;
	char endpoint[96];
	if (port < 1024)
		return -1;
	if (inet_pton(AF_INET, address, &ipv4) == 1) {
		uint32_t addr = ntohl(ipv4.s_addr);
		if (!(addr >> 24) || (addr >> 28) >= 14)
			return -1;
		snprintf(endpoint, sizeof(endpoint), "tcp:%s:%u", address, (unsigned)port);
	} else if (inet_pton(AF_INET6, address, &ipv6) == 1) {
		if (IN6_IS_ADDR_UNSPECIFIED(&ipv6) || IN6_IS_ADDR_MULTICAST(&ipv6) ||
		    IN6_IS_ADDR_V4MAPPED(&ipv6) || IN6_IS_ADDR_LINKLOCAL(&ipv6))
			return -1;
		snprintf(endpoint, sizeof(endpoint), "tcp:[%s]:%u", address, (unsigned)port);
	} else {
		return -1;
	}
	return xp_socket_open(endpoint, 0);
}

static void reverse_tag(const unsigned char token[32], const unsigned char pub[32],
			const unsigned char recv[32], const unsigned char challenge[16],
			const unsigned char fresh[16], int ack, unsigned char out[32])
{
	unsigned char buf[104] = { 'X', 'F', 'R', 'E', 'V', '6', 0, 0 };
	buf[7] = (unsigned char)ack;
	memcpy(buf + 8, pub, 32);
	memcpy(buf + 40, recv, 32);
	memcpy(buf + 72, challenge, 16);
	memcpy(buf + 88, fresh, 16);
	xf_hmac(token, 32, buf, sizeof(buf), out);
}

static int same_tag(const unsigned char a[32], const unsigned char b[32])
{
	unsigned diff = 0;
	for (size_t i = 0; i < 32; i++)
		diff |= a[i] ^ b[i];
	return !diff;
}

/* The idle stream occupies only one socket per receiving device. The
 * receiver claims it before either side starts the usual Noise session. */
int xn_reverse_offer(int fd, const unsigned char token[32], const unsigned char pub[32],
		     const unsigned char recv[32], const unsigned char challenge[16],
		     int64_t deadline)
{
	unsigned char msg[48], expected[32], ack[32];
	if (xf_random(msg, 16))
		return -1;
	reverse_tag(token, pub, recv, challenge, msg, 0, msg + 16);
	reverse_tag(token, pub, recv, challenge, msg, 1, expected);
	if (xp_pair_io(fd, msg, sizeof(msg), 1, deadline) ||
	    xp_pair_io(fd, ack, sizeof(ack), 0, deadline))
		return -1;
	if (!same_tag(ack, expected))
		return -1;
	reverse_tag(token, pub, recv, challenge, msg, 2, expected);
	return xp_pair_io(fd, expected, sizeof(expected), 1, deadline);
}

/* There is one non-blocking listener per publication so parallel range
 * threads cannot steal a different publisher's first-contact stream. */
int xn_reverse_take(const struct xh_node *node, const struct xp_device_key *secret)
{
	struct pollfd p = { node->reverse_fd, POLLIN, 0 };
	int64_t end = xp_monotonic_ms() + 12000;
	unsigned char self[32];
	if (p.fd < 0)
		return -1;
	xp_device_public(self, secret);
	for (;;) {
		unsigned char msg[48], tag[32], receipt[32];
		int64_t left = end - xp_monotonic_ms(), header_end;
		int fd, flags, ready;
		if (left <= 0)
			return -1;
		ready = poll(&p, 1, (int)left);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0 || !(p.revents & POLLIN))
			return -1;
		fd = accept(p.fd, NULL, NULL);
		if (fd < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK ||
			    errno == ECONNABORTED)
				continue;
			return -1;
		}
		flags = fcntl(fd, F_GETFL);
		/* Leave room for the receiver's acknowledgement and the
		 * publisher's live receipt over a high-latency WAN. */
		header_end = xp_monotonic_ms() + 2400;
		if (header_end > end)
			header_end = end;
		if (flags >= 0 && !xn_socket_options(fd) &&
		    !fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) &&
		    !xp_pair_io(fd, msg, sizeof(msg), 0, header_end)) {
			reverse_tag(node->token, node->pub, self, node->challenge, msg, 0, tag);
			if (same_tag(tag, msg + 16)) {
				reverse_tag(node->token, node->pub, self, node->challenge, msg, 1, tag);
				if (!xp_pair_io(fd, tag, sizeof(tag), 1, header_end) &&
				    !xp_pair_io(fd, receipt, sizeof(receipt), 0, header_end)) {
					reverse_tag(node->token, node->pub, self, node->challenge, msg, 2, tag);
					if (same_tag(tag, receipt))
						return fd;
				}
			}
		}
		close(fd);
	}
}
