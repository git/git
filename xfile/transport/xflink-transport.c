/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "xfile/transport/xflink-transport.h"
#include "xfile/identity/device-key.h"
#include "xfile/transport/xfrelay.h"
#include "xfile/transport/xfrnet.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* IK pins the discovered publisher key and exposes the actual initiator
 * key to the publisher. Prove group membership inside that channel, in
 * both directions, including a fresh session key to prevent reuse. */
static void proof(const struct xp_session *s, const struct xh_config *cfg,
		  int client, int server_proof, unsigned char out[32])
{
	unsigned char transcript[8 + 16 + 32] = { 'X','F','L','I','N','K',5,0 };
	transcript[7] = (unsigned char)server_proof;
	memcpy(transcript + 8, cfg->workspace, 16);
	memcpy(transcript + 24, client ? s->send_key : s->recv_key, 32);
	xf_hmac(cfg->token, 32, transcript, sizeof(transcript), out);
	xf_wipe(transcript, sizeof(transcript));
}

static int group_handshake(struct xp_session *s, const struct xh_config *cfg, int client)
{
	unsigned char tag[32], other[32];
	size_t n;
	unsigned diff = 0;
	int rc = 6;
	if (client) {
		proof(s, cfg, client, 0, tag);
		if (xp_send(s, tag, sizeof(tag)))
			goto done;
	}
	proof(s, cfg, client, client, tag);
	if (xp_recv(s, other, sizeof(other), &n) || n != sizeof(tag))
		goto done;
	for (size_t i = 0; i < sizeof(tag); i++)
		diff |= tag[i] ^ other[i];
	if (diff)
		goto done;
	if (!client) {
		proof(s, cfg, client, 1, tag);
		if (xp_send(s, tag, sizeof(tag)))
			goto done;
	}
	s->deadline_ms = 0;
	rc = 0;
done:
	xf_wipe(tag, sizeof(tag));
	xf_wipe(other, sizeof(other));
	return rc;
}

static int establish(struct xp_session *s, int fd, const struct xh_config *cfg,
		     const struct xp_device_key *secret, const unsigned char *target,
		     int timeout_ms)
{
	int64_t now = xp_monotonic_ms();
	if (now < 0 || xp_device_handshake(s, fd, !!target, secret, target,
					  cfg->workspace, now + timeout_ms))
		return 6;
	return group_handshake(s, cfg, !!target);
}

int xp_link_accept(struct xp_session *s, int fd, const struct xh_config *cfg,
		   const struct xp_device_key *secret)
{
	return establish(s, fd, cfg, secret, NULL, 10000);
}

static const void *network_bytes(const struct sockaddr *addr)
{
	if (addr->sa_family == AF_INET)
		return &((const struct sockaddr_in *)addr)->sin_addr;
	return &((const struct sockaddr_in6 *)addr)->sin6_addr;
}

/* A remote participant may suggest a private LAN address only on a
 * directly attached subnet. Never use the offered address as a hostname. */
static int on_link(const char *text)
{
	unsigned char value[16];
	int family = inet_pton(AF_INET, text, value) == 1 ? AF_INET : AF_INET6;
	size_t len = family == AF_INET ? 4 : 16;
	struct ifaddrs *list, *it;
	int match = 0;
	if (inet_pton(family, text, value) != 1 || getifaddrs(&list))
		return 0;
	for (it = list; it && !match; it = it->ifa_next) {
		const unsigned char *addr, *mask;
		unsigned diff = 0;
		if (!it->ifa_addr || it->ifa_addr->sa_family != family ||
		    !it->ifa_netmask || it->ifa_netmask->sa_family != family)
			continue;
		addr = network_bytes(it->ifa_addr);
		mask = network_bytes(it->ifa_netmask);
		for (size_t i = 0; i < len; i++)
			diff |= (value[i] ^ addr[i]) & mask[i];
		match = !diff;
	}
	freeifaddrs(list);
	return match;
}

static int candidate(struct xp_session *s, const char *address, uint16_t port,
		     const struct xh_config *cfg, const struct xp_device_key *secret,
		     const unsigned char pub[32])
{
	unsigned char raw[16];
	char tcp[96];
	int fd;
	if (inet_pton(AF_INET, address, raw) == 1)
		snprintf(tcp, sizeof(tcp), "tcp:%s:%u", address, (unsigned)port);
	else if (inet_pton(AF_INET6, address, raw) == 1)
		snprintf(tcp, sizeof(tcp), "tcp:[%s]:%u", address, (unsigned)port);
	else
		return 5;
	fd = xp_socket_open(tcp, 0);
	if (fd < 0)
		return 5;
	if (!establish(s, fd, cfg, secret, pub, 1800)) {
		return 0;
	}
	close(fd);
	return 6;
}

static int git_candidate(struct xp_session *s, const char *addr, const struct xh_node *src,
			 const struct xh_config *cfg, const struct xp_device_key *sk)
{
	int fd = xn_dial(addr, src->port);
	if (fd < 0)
		return 5;
	if (!establish(s, fd, cfg, sk, src->pub, 1800))
		return 0;
	close(fd);
	return 6;
}

static int git_reverse(struct xp_session *s, const struct xh_node *src,
		       const struct xh_config *cfg, const struct xp_device_key *sk, int *kind)
{
	int fd = xn_reverse_take(src, sk);
	if (fd < 0)
		return 5;
	if (!establish(s, fd, cfg, sk, src->pub, 3000)) {
		if (kind)
			*kind = 2;
		return 0;
	}
	close(fd);
	return 6;
}

static int git_connect(struct xp_session *s, const struct xh_config *base,
		       const struct xh_node *src, const struct xp_device_key *sk,
		       int prefer_reverse, int *kind)
{
	struct xh_config cfg = *base;
	int rc = 5;
	memcpy(cfg.token, src->token, sizeof(cfg.token));
	if (prefer_reverse && !git_reverse(s, src, &cfg, sk, kind))
		rc = 0;
	else if (*src->local && !git_candidate(s, src->local, src, &cfg, sk))
		rc = 0;
	else if (*src->address && strcmp(src->address, src->local) &&
		 !git_candidate(s, src->address, src, &cfg, sk))
		rc = 0;
	else if (!prefer_reverse)
		rc = git_reverse(s, src, &cfg, sk, kind);
	xf_wipe(cfg.token, sizeof(cfg.token));
	return rc;
}

int xp_link_connect(struct xp_session *s, const struct xp_profile *p,
		    const struct xp_node *node, const struct xp_device_key *secret, int *relayed)
{
	const struct xh_node *peer = p->linked_nodes + (node - p->nodes);
	int fd, rc;
	if (relayed)
		*relayed = 0;
	if (p->link->git_routes)
		return git_connect(s, p->link, peer, secret, node->prefer_relay == 2, relayed);
	if (peer->port >= 1024 && !p->link->relay_only && !node->prefer_relay) {
		if (*peer->local && strcmp(peer->local, peer->address) &&
		    on_link(peer->local) && !candidate(s, peer->local, peer->port, p->link, secret, node->pub))
			return 0;
		if (!candidate(s, peer->address, peer->port, p->link, secret, node->pub))
			return 0;
	}
	fd = xh_dial(p->link, node->pub);
	if (fd < 0)
		return 5;
	rc = establish(s, fd, p->link, secret, node->pub, 10000);
	if (rc)
		close(fd);
	else if (relayed)
		*relayed = 1;
	return rc;
}

/* Ask the kernel for an unused port. Failure to listen never prevents an
 * outbound-only publisher from using the coordinator. */
int xp_link_listen(uint16_t *port)
{
	struct sockaddr_storage ss;
	for (int i = 0; i < 2; i++) {
		int family = i ? AF_INET : AF_INET6;
		int fd = socket(family, SOCK_STREAM, 0), off = 0;
		socklen_t n;
		if (fd < 0)
			continue;
		memset(&ss, 0, sizeof(ss));
		ss.ss_family = family;
		n = family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
		if ((family == AF_INET6 && setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off))) ||
		    fcntl(fd, F_SETFD, FD_CLOEXEC) || bind(fd, (struct sockaddr *)&ss, n) ||
		    listen(fd, XP_LINK_BACKLOG) || getsockname(fd, (struct sockaddr *)&ss, &n)) {
			close(fd);
			continue;
		}
		*port = ntohs(family == AF_INET ? ((struct sockaddr_in *)&ss)->sin_port :
						 ((struct sockaddr_in6 *)&ss)->sin6_port);
		return fd;
	}
	return -1;
}
