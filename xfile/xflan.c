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
#include "xfrelay.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <ifaddrs.h>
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
int xp_lan_open(const struct xp_profile *p)
{
	int one = 1, fd;
	struct ip_mreq membership;
	struct sockaddr_in bindaddr;
	struct in_addr any;
	uint32_t mask;
	if (inet_pton(AF_INET, p->discovery, &membership.imr_interface) != 1 ||
	    interface_mask(membership.imr_interface, &mask))
		return -1;
	inet_pton(AF_INET, DISC_GROUP, &membership.imr_multiaddr);
	fd = udp_fd();
	if (fd < 0)
		return -1;
	any.s_addr = htonl(INADDR_ANY);
	addr4(&bindaddr, any, DISC_PORT);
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
