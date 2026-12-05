/* The relay pairs two outbound sockets. It never dials another host or
 * receives a vault key. A relay key controls admission to this single lane.
 * Only the Noise endpoint authenticates the peer and authorizes an item. */
#include "xfrelay.h"
#include "xfcrypto.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#ifndef MSG_NOSIGNAL
# define MSG_NOSIGNAL 0
#endif

static int transfer(int fd, unsigned char *buf, size_t len, int writing)
{
	while (len) {
		ssize_t n = writing ? send(fd, buf, len, MSG_NOSIGNAL) : recv(fd, buf, len, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		buf += n;
		len -= (size_t)n;
	}
	return 0;
}

static int timeout_fd(int fd, int seconds)
{
	struct timeval t = { 0, 0 };
	t.tv_sec = seconds;
	return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t)) ||
	       setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
}

static int read_key(unsigned char key[32])
{
	const char *path = getenv("XFILE_RELAY_KEY_FILE");
	struct stat st;
	size_t got = 0;
	int fd, rc = -1;
	if (!path || path[0] != '/')
		return -1;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
	    st.st_uid != geteuid() || (st.st_mode & 077) || st.st_size != 32)
		goto done;
	while (got < 32) {
		ssize_t n = read(fd, key + got, 32 - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			goto done;
		got += (size_t)n;
	}
	rc = 0;
done:
	close(fd);
	return rc;
}

static int same_mac(const unsigned char a[32], const unsigned char b[32])
{
	unsigned char d = 0;
	size_t i;
	for (i = 0; i < 32; i++)
		d |= a[i] ^ b[i];
	return d == 0;
}

/* domain byte, publisher/client role, independent server and client nonces. */
static int authenticate(int fd, const unsigned char key[32], int server, int role)
{
	unsigned char transcript[66] = { 0 }, reply[65], tag[32];
	int result = -1;
	transcript[0] = 'C';
	if (server) {
		if (xf_random(transcript + 2, 32) || transfer(fd, transcript + 2, 32, 1) ||
		    transfer(fd, reply, sizeof(reply), 0) || reply[0] > 1)
			goto done;
		transcript[1] = reply[0];
		memcpy(transcript + 34, reply + 1, 32);
		xf_hmac(key, 32, transcript, sizeof(transcript), tag);
		if (!same_mac(tag, reply + 33))
			goto done;
		transcript[0] = 'S';
		xf_hmac(key, 32, transcript, sizeof(transcript), tag);
		if (transfer(fd, tag, 32, 1))
			goto done;
	} else {
		if (transfer(fd, transcript + 2, 32, 0) || xf_random(transcript + 34, 32))
			goto done;
		reply[0] = transcript[1] = (unsigned char)role;
		memcpy(reply + 1, transcript + 34, 32);
		xf_hmac(key, 32, transcript, sizeof(transcript), reply + 33);
		if (transfer(fd, reply, sizeof(reply), 1) || transfer(fd, reply, 32, 0))
			goto done;
		transcript[0] = 'S';
		xf_hmac(key, 32, transcript, sizeof(transcript), tag);
		if (!same_mac(tag, reply))
			goto done;
	}
	result = transcript[1];
done:
	xf_wipe(transcript, sizeof(transcript));
	xf_wipe(reply, sizeof(reply));
	xf_wipe(tag, sizeof(tag));
	return result;
}

int xp_relay_stream(const char *ep, int publish)
{
	unsigned char key[32] = { 0 }, ack = 0;
	char addr[512];
	int fd = -1;
	if (strncmp(ep, "relay:", 6) || strlen(ep + 6) >= sizeof(addr) - 4 || read_key(key))
		goto done;
	memcpy(addr, "tcp:", 4);
	memcpy(addr + 4, ep + 6, strlen(ep + 6) + 1);
	fd = xp_socket_open(addr, 0);
	if (fd >= 0 && (authenticate(fd, key, 0, publish) < 0 || timeout_fd(fd, publish ? 80 : 10) ||
			transfer(fd, &ack, 1, 0) || ack != 0xa1 || timeout_fd(fd, 15))) {
		close(fd);
		fd = -1;
	}
done:
	xf_wipe(key, sizeof(key));
	return fd;
}

struct pipe_buf {
	unsigned char b[32768];
	size_t off, len;
	int eof, closed;
};

/* Two bounded buffers preserve backpressure in either direction. */
static void pump(int f[2])
{
	struct pipe_buf buf[2] = { 0 };
	int i;
	for (i = 0; i < 2; i++) {
		int flags = fcntl(f[i], F_GETFL);
		if (flags < 0 || fcntl(f[i], F_SETFL, flags | O_NONBLOCK))
			return;
	}
	for (;;) {
		struct pollfd p[2] = { { f[0], 0, 0 }, { f[1], 0, 0 } };
		int ready;
		for (i = 0; i < 2; i++) {
			if (!buf[i].len && !buf[i].eof)
				p[i].events |= POLLIN;
			if (buf[1 - i].len)
				p[i].events |= POLLOUT;
			if (buf[i].eof && !buf[i].len && !buf[i].closed) {
				shutdown(f[1 - i], SHUT_WR);
				buf[i].closed = 1;
			}
		}
		if (buf[0].closed && buf[1].closed)
			break;
		ready = poll(p, 2, 60000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			break;
		for (i = 0; i < 2; i++) {
			ssize_t n;
			struct pipe_buf *w = &buf[1 - i];
			if (p[i].revents & (POLLERR | POLLNVAL))
				return;
			if ((p[i].revents & (POLLIN | POLLHUP)) && !buf[i].eof && !buf[i].len) {
				n = recv(f[i], buf[i].b, sizeof(buf[i].b), 0);
				if (n > 0) {
					buf[i].len = (size_t)n;
					buf[i].off = 0;
				} else if (!n)
					buf[i].eof = 1;
				else if (errno != EAGAIN && errno != EINTR && errno != EWOULDBLOCK)
					return;
			}
			if ((p[i].revents & POLLOUT) && w->len) {
				n = send(f[i], w->b + w->off, w->len, MSG_NOSIGNAL);
				if (n > 0) {
					w->off += (size_t)n;
					w->len -= (size_t)n;
				} else if (n < 0 && errno != EAGAIN && errno != EINTR && errno != EWOULDBLOCK)
					return;
			}
		}
	}
}

int xp_relay_run(const char *ep)
{
	unsigned char key[32] = { 0 }, ack = 0xa1;
	int listener, slots[2] = { -1, -1 }, rc = 4;
	time_t since[2] = { 0, 0 };
	if (strncmp(ep, "tcp:", 4) || read_key(key))
		goto done;
	listener = xp_socket_open(ep, 1);
	if (listener < 0) {
		rc = 5;
		goto done;
	}
	for (;;) {
		struct pollfd p = { listener, POLLIN, 0 };
		int fd, role, i, r = poll(&p, 1, 1000);
		for (i = 0; i < 2; i++) {
			if (slots[i] >= 0 && time(NULL) - since[i] > (i ? 70 : 8)) {
				close(slots[i]);
				slots[i] = -1;
			}
		}
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			break;
		if (!r)
			continue;
		fd = accept(listener, NULL, NULL);
		if (fd < 0)
			continue;
		if (fcntl(fd, F_SETFD, FD_CLOEXEC) || timeout_fd(fd, 3)) {
			close(fd);
			continue;
		}
		role = authenticate(fd, key, 1, 0);
		if (role < 0 || slots[role] >= 0) {
			close(fd);
			continue;
		}
		slots[role] = fd;
		since[role] = time(NULL);
		if (slots[0] >= 0 && slots[1] >= 0) {
			if (!transfer(slots[0], &ack, 1, 1) && !transfer(slots[1], &ack, 1, 1))
				pump(slots);
			close(slots[0]);
			close(slots[1]);
			slots[0] = slots[1] = -1;
		}
	}
	if (slots[0] >= 0)
		close(slots[0]);
	if (slots[1] >= 0)
		close(slots[1]);
	close(listener);
	rc = 7;
done:
	xf_wipe(key, sizeof(key));
	return rc;
}
