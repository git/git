/* SPDX-License-Identifier: GPL-2.0-only */
/* Linux integration fixture, loaded only by the test receiver. Refuse
 * direct IP connections but allow its loopback test coordinator. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

int connect(int fd, const struct sockaddr *addr, socklen_t len)
{
	int (*native_connect)(int, const struct sockaddr *, socklen_t);
	const char *hub_port = getenv("XFILE_TEST_HUB_PORT");
	const char *marker = getenv("XFILE_TEST_BLOCKED");
	int permitted = 0;

	if (hub_port && marker && addr &&
	    (addr->sa_family == AF_INET || addr->sa_family == AF_INET6)) {
		if (addr->sa_family == AF_INET && len >= sizeof(struct sockaddr_in)) {
			const struct sockaddr_in *ip = (const struct sockaddr_in *)addr;
			permitted = ip->sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
				    ntohs(ip->sin_port) == atoi(hub_port);
		}
		if (!permitted) {
			int log_fd = open(marker, O_WRONLY | O_CREAT | O_CLOEXEC |
						 O_NOFOLLOW, 0600);
			if (log_fd >= 0)
				close(log_fd);
			errno = ECONNREFUSED;
			return -1;
		}
	}
	native_connect = dlsym(RTLD_NEXT, "connect");
	if (!native_connect) {
		errno = ENOSYS;
		return -1;
	}
	return native_connect(fd, addr, len);
}
