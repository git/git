/* SPDX-License-Identifier: GPL-2.0-only */
/* Uses a new private scratch directory as its working directory. */
#define _POSIX_C_SOURCE 200809L
#include "xfpeer_int.h"
#include "xfrate.h"
#include <errno.h>
#include <stdio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>

int xp_home(char out[XV_PATH])
{
	return getcwd(out, XV_PATH) ? 0 : 4;
}
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "rate test failed at line %d\n", __LINE__); exit(1); } } while (0)
int main(void)
{
	unsigned char a[32] = {1}, b[32] = {2};
	struct timespec pause = {0, 200000000};
	int fd[8], status;
	pid_t child;
	unsigned i;
	for (i = 0; i < 24; i++)
		CHECK(xr_allow_list(a));
	CHECK(!xr_allow_list(a) && xr_allow_list(b));
	CHECK(!nanosleep(&pause, NULL) && xr_allow_list(a));
	for (i = 0; i < 8; i++)
		CHECK((fd[i] = xr_stream_slot(i % 2)) >= 0);
	CHECK(xr_stream_slot(0) < 0);
	child = fork();
	CHECK(child >= 0);
	if (!child) {
		for (i = 0; i < 8; i++)
			xr_stream_release(fd[i]);
		_exit(xr_stream_slot(1) < 0 ? 0 : 1);
	}
	CHECK(waitpid(child,&status,0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
	xr_stream_release(fd[0]);
	CHECK((fd[0] = xr_stream_slot(1)) >= 0);
	for (i = 0; i < 8; i++)
		xr_stream_release(fd[i]);
	CHECK(!xr_retry_dial(EACCES, 0, xr_clock_ms()));
	CHECK(!xr_retry_dial(ECONNREFUSED, 2, xr_clock_ms()));
	CHECK(xr_retry_dial(ECONNREFUSED, 0, xr_clock_ms()));
	puts("PASS per-identity query refill, independent grants, combined eight-stream limit across processes, bounded retry");
	return 0;
}
