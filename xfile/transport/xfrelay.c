/* The relay pairs two outbound sockets. It never dials another host or
 * receives a vault key. A relay key controls admission to this single lane.
 * Only the Noise endpoint authenticates the peer and authorizes an item. */
#include "xfile/transport/xfrelay.h"
#include "xfile/transport/xfrate.h"
#ifndef NO_PTHREADS
#include <pthread.h>
#endif
#include "xfile/crypto/xfcrypto.h"
#include "xfile/crypto/noise.h"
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
#define RELAY_PROBE 2
#ifndef MSG_NOSIGNAL
# define MSG_NOSIGNAL 0
#endif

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
static int authenticate(int fd, const unsigned char key[32], int server, int role, int timeout)
{
	unsigned char transcript[66] = { 0 }, reply[65], tag[32];
	int result = -1;
	int64_t deadline = xp_monotonic_ms();

	if (deadline < 0)
		return -1;
	deadline += timeout;
	transcript[0] = 'C';
	if (server) {
		if (xf_random(transcript + 2, 32) || xp_pair_io(fd, transcript + 2, 32, 1, deadline) ||
		    xp_pair_io(fd, reply, sizeof(reply), 0, deadline) || reply[0] > RELAY_PROBE)
			goto done;
#ifdef NO_PTHREADS
		if (reply[0] == RELAY_PROBE)
			goto done;
#endif
		transcript[1] = reply[0];
		memcpy(transcript + 34, reply + 1, 32);
		xf_hmac(key, 32, transcript, sizeof(transcript), tag);
		if (!same_mac(tag, reply + 33))
			goto done;
		transcript[0] = 'S';
		xf_hmac(key, 32, transcript, sizeof(transcript), tag);
		if (xp_pair_io(fd, tag, 32, 1, deadline))
			goto done;
	} else {
		if (xp_pair_io(fd, transcript + 2, 32, 0, deadline) || xf_random(transcript + 34, 32))
			goto done;
		reply[0] = transcript[1] = (unsigned char)role;
		memcpy(reply + 1, transcript + 34, 32);
		xf_hmac(key, 32, transcript, sizeof(transcript), reply + 33);
		if (xp_pair_io(fd, reply, sizeof(reply), 1, deadline) || xp_pair_io(fd, reply, 32, 0, deadline))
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

/* The extended role is covered by both existing HMAC transcripts. An old
 * relay closes an unknown role; its data protocol remains fully usable.
 * A dropped probe never causes a peer switch or a weaker data handshake. */
int xp_relay_can_multiplex(const char *ep)
{
#ifndef NO_PTHREADS
	unsigned char key[32] = { 0 };
	char addr[512];
	int fd = -1, ok = 0;
	if (!strncmp(ep, "relay:", 6) && strlen(ep + 6) < sizeof(addr) - 4 && !read_key(key)) {
		memcpy(addr, "tcp:", 4);
		memcpy(addr + 4, ep + 6, strlen(ep + 6) + 1);
		fd = xp_socket_open(addr, 0);
		if (fd >= 0 && !timeout_fd(fd, 1))
			ok = authenticate(fd, key, 0, RELAY_PROBE, 1000) == RELAY_PROBE;
	}
	if (fd >= 0)
		close(fd);
	xf_wipe(key, sizeof(key));
	return ok;
#else
	(void)ep;
	return 0;
#endif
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
	if (fd >= 0 && (authenticate(fd, key, 0, publish, 15000) < 0 || timeout_fd(fd, publish ? 80 : 10) ||
			xp_pair_io(fd, &ack, 1, 0, 0) || ack != 0xa1 || timeout_fd(fd, 15))) {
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
void xp_relay_pump(int f[2])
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

#define RELAY_CAPACITY 8
struct relay_wait {
	int fd;
	uint64_t since;
};
struct relay_queue {
	struct relay_wait wait[RELAY_CAPACITY];
	unsigned count;
};

static void pop_wait(struct relay_queue *q)
{
	q->count--;
	memmove(q->wait, q->wait + 1, q->count * sizeof(q->wait[0]));
}

/* Until the pairing ACK neither endpoint sends application data.
 * Discard disconnected waiters before matching a restarted publisher. */
static void expire_waiters(struct relay_queue *q, uint64_t now, unsigned limit)
{
	while (q->count) {
		struct pollfd p = { q->wait[0].fd, POLLIN, 0 };
		int ready;

		do {
			ready = poll(&p, 1, 0);
		} while (ready < 0 && errno == EINTR);
		if (!ready && now - q->wait[0].since < limit)
			break;
		close(p.fd);
		pop_wait(q);
	}
}

static void start_pair(int pair[2])
{
	unsigned char ack = 0xa1;
	if (!xp_pair_io(pair[0], &ack, 1, 1, 0) && !xp_pair_io(pair[1], &ack, 1, 1, 0))
		xp_relay_pump(pair);
}

#ifndef NO_PTHREADS
/* Stable per-process slots. Pump threads own their descriptor pair. */
struct relay_task {
	int fd[2];
	int active;
};
static struct relay_task tasks[RELAY_CAPACITY];
static pthread_mutex_t tasks_lock;
static pthread_cond_t drained;
static pthread_once_t tasks_once = PTHREAD_ONCE_INIT;
static int tasks_init_error;

static void init_tasks(void)
{
	tasks_init_error = pthread_mutex_init(&tasks_lock, NULL);
	if (tasks_init_error)
		return;
	tasks_init_error = pthread_cond_init(&drained, NULL);
	if (tasks_init_error)
		pthread_mutex_destroy(&tasks_lock);
}

static void *pump_worker(void *arg)
{
	struct relay_task *t = arg;
	start_pair(t->fd);
	pthread_mutex_lock(&tasks_lock);
	close(t->fd[0]);
	close(t->fd[1]);
	t->active = 0;
	pthread_cond_signal(&drained);
	pthread_mutex_unlock(&tasks_lock);
	return NULL;
}
#endif

/* Acknowledgements are issued only once both admissions have succeeded.
 * A previous relay or peer sees the same two-nonce handshake and wire bytes. */
static void pair_streams(int a, int b)
{
#ifndef NO_PTHREADS
	pthread_attr_t attr;
	unsigned i;
	if (pthread_attr_init(&attr))
		goto close_pair;
	if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)) {
		pthread_attr_destroy(&attr);
		goto close_pair;
	}
	pthread_mutex_lock(&tasks_lock);
	for (i = 0; i < RELAY_CAPACITY; i++) {
		pthread_t thread;
		if (tasks[i].active)
			continue;
		tasks[i].fd[0] = a;
		tasks[i].fd[1] = b;
		tasks[i].active = 1;
		if (!pthread_create(&thread, &attr, pump_worker, &tasks[i])) {
			pthread_mutex_unlock(&tasks_lock);
			pthread_attr_destroy(&attr);
			return;
		}
		tasks[i].active = 0;
		break;
	}
	pthread_mutex_unlock(&tasks_lock);
	pthread_attr_destroy(&attr);
close_pair:
#else
	int pair[2] = { a, b };
	start_pair(pair);
#endif
	close(a);
	close(b);
}

int xp_relay_run(const char *ep)
{
	unsigned char key[32] = { 0 };
	struct relay_queue queue[2] = { 0 };
	int listener, rc = 4;
	unsigned i;
	if (strncmp(ep, "tcp:", 4) || read_key(key))
		goto done;
	listener = xp_socket_open(ep, 1);
	if (listener < 0) {
		rc = 5;
		goto done;
	}
#ifndef NO_PTHREADS
	if (pthread_once(&tasks_once, init_tasks) || tasks_init_error) {
		close(listener);
		rc = 7;
		goto done;
	}
#endif
	for (;;) {
		struct pollfd p = { listener, POLLIN, 0 };
		int fd, role, r = poll(&p, 1, 1000);
		uint64_t now = xr_clock_ms();
		expire_waiters(&queue[0], now, 8000);
		expire_waiters(&queue[1], now, 70000);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL)))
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
		role = authenticate(fd, key, 1, 0, 3000);
		now = xr_clock_ms();
		expire_waiters(&queue[0], now, 8000);
		expire_waiters(&queue[1], now, 70000);
		if (role == RELAY_PROBE || role < 0 || queue[role].count >= RELAY_CAPACITY) {
			close(fd);
			continue;
		}
		queue[role].wait[queue[role].count++] = (struct relay_wait){ fd, now };
		if (queue[0].count && queue[1].count) {
			pair_streams(queue[0].wait[0].fd, queue[1].wait[0].fd);
			pop_wait(&queue[0]);
			pop_wait(&queue[1]);
		}
	}
	for (i = 0; i < 2; i++)
		while (queue[i].count) {
			close(queue[i].wait[0].fd);
			pop_wait(&queue[i]);
		}
	close(listener);
#ifndef NO_PTHREADS
	pthread_mutex_lock(&tasks_lock);
	for (i = 0; i < RELAY_CAPACITY; i++)
		if (tasks[i].active) {
			shutdown(tasks[i].fd[0], SHUT_RDWR);
			shutdown(tasks[i].fd[1], SHUT_RDWR);
		}
	for (;;) {
		for (i = 0; i < RELAY_CAPACITY && !tasks[i].active; i++)
			;
		if (i == RELAY_CAPACITY)
			break;
		pthread_cond_wait(&drained, &tasks_lock);
	}
	pthread_mutex_unlock(&tasks_lock);
#endif
	rc = 7;
done:
	xf_wipe(key, sizeof(key));
	return rc;
}
