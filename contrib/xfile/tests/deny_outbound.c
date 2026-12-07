/* SPDX-License-Identifier: GPL-2.0-only */
/* Linux-only socket fault injection for the receiving test process. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <sys/socket.h>

int connect(int fd, const struct sockaddr *sa, socklen_t len)
{
	int type;
	socklen_t n = sizeof(type);
	int (*real_connect)(int, const struct sockaddr *, socklen_t) = dlsym(RTLD_NEXT, "connect");
	if (sa && (sa->sa_family == AF_INET || sa->sa_family == AF_INET6) &&
	    !getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &n) && type == SOCK_STREAM) {
		errno = ECONNREFUSED;
		return -1;
	}
	if (!real_connect) {
		errno = ENOSYS;
		return -1;
	}
	return real_connect(fd, sa, len);
}
