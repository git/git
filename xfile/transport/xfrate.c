/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "xfile/transport/xfrate.h"
#include "xfile/transport/xfpeer_int.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef NO_PTHREADS
#include <pthread.h>
#endif

#define LIST_BURST 24
#define TOKEN_MS 125
#define STREAMS 8
/* Use milliseconds of refill credit so there is no floating point rounding. */
struct budget {
	unsigned char peer[32];
	unsigned credit;
	unsigned long long updated;
};
static struct budget budgets[XP_MAX_PEERS];
#ifndef NO_PTHREADS
static pthread_mutex_t budget_lock;
static pthread_once_t budget_once = PTHREAD_ONCE_INIT;
static int budget_init_error;

static void init_budget_lock(void)
{
	budget_init_error = pthread_mutex_init(&budget_lock, NULL);
}
#endif

unsigned long long xr_clock_ms(void)
{
	struct timespec t;
	if (clock_gettime(CLOCK_MONOTONIC, &t))
		return 0;
	return (unsigned long long)t.tv_sec * 1000 + (unsigned long long)t.tv_nsec / 1000000;
}

static int charge(const unsigned char peer[32], unsigned long long now)
{
	const unsigned capacity = LIST_BURST * TOKEN_MS;
	struct budget *old = NULL;
	size_t i;
	for (i = 0; i < XP_MAX_PEERS; i++) {
		struct budget *b = budgets + i;
		if (b->updated && !memcmp(b->peer, peer, 32)) {
			unsigned long long elapsed = now >= b->updated ? now - b->updated : 0;
			b->credit += elapsed < capacity - b->credit ? (unsigned)elapsed : capacity - b->credit;
			b->updated = now;
			if (b->credit < TOKEN_MS)
				return 0;
			b->credit -= TOKEN_MS;
			return 1;
		}
		if (!old && (!b->updated || (now >= b->updated && now - b->updated >= capacity)))
			old = b;
	}
	if (!old)
		return 0;
	memcpy(old->peer, peer, 32);
	old->updated = now;
	old->credit = capacity - TOKEN_MS;
	return 1;
}

int xr_allow_list(const unsigned char peer[32])
{
	unsigned long long now = xr_clock_ms();
	int ok;
	if (!now)
		return 0;
#ifndef NO_PTHREADS
	if (pthread_once(&budget_once, init_budget_lock) || budget_init_error ||
	    pthread_mutex_lock(&budget_lock))
		return 0;
#endif
	ok = charge(peer, now);
#ifndef NO_PTHREADS
	pthread_mutex_unlock(&budget_lock);
#endif
	return ok;
}

int xr_stream_slot(int serving)
{
	char root[XV_PATH], name[32];
	struct stat sb;
	int dir, i, fd = -1;
	(void)serving; /* Both roles intentionally draw from the same identity's pool. */
	if (xp_home(root))
		return -1;
	dir = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir < 0)
		return -1;
	if (fstat(dir, &sb) || !S_ISDIR(sb.st_mode) || sb.st_uid != geteuid() || (sb.st_mode & 077))
		goto out;
	for (i = 0; i < STREAMS; i++) {
		snprintf(name, sizeof(name), "stream-%d.lock", i);
		fd = openat(dir, name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
		if (fd < 0)
			break;
		if (fstat(fd, &sb) || !S_ISREG(sb.st_mode) || sb.st_nlink != 1 ||
		    sb.st_uid != geteuid() || (sb.st_mode & 077)) {
			close(fd);
			fd = -1;
			break;
		}
		if (!flock(fd, LOCK_EX | LOCK_NB))
			break;
		{
			int busy = errno == EWOULDBLOCK || errno == EAGAIN;
			close(fd);
			fd = -1;
			if (!busy)
				break;
		}
	}
out:
	close(dir);
	return fd;
}

void xr_stream_release(int fd)
{
	if (fd >= 0)
		close(fd);
}

int xr_retry_dial(int error_number, unsigned attempt, unsigned long long start_ms)
{
	struct timespec delay;
	unsigned long long now = xr_clock_ms();
	unsigned ms;
	if (attempt >= 2 || !start_ms || now < start_ms)
		return 0;
	if (error_number != ECONNREFUSED && error_number != ECONNRESET &&
	    error_number != ENETUNREACH && error_number != EHOSTUNREACH &&
	    error_number != ETIMEDOUT && error_number != EAGAIN)
		return 0;
	ms = 50U << attempt;
	if (now - start_ms + ms > 250)
		return 0;
	delay.tv_sec = 0;
	delay.tv_nsec = (long)ms * 1000000;
	/* An interruption ends this retry instead of swallowing cancellation. */
	return !nanosleep(&delay, NULL);
}
