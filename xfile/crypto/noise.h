/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_NOISE_H
#define XFILE_NOISE_H

#include <stddef.h>
#include <stdint.h>

#define XP_FRAME     32768
/* Distinguish a closed stream from a protocol error or an expired budget. */
#define XP_IO_CLOSED (-2)

struct xp_session {
	int fd;
	/* Optional transport lease. Never serialized or used during handshake. */
	void *lease;
	int (*renew)(void *lease);
	int disconnected;
	unsigned char send_key[32], recv_key[32], remote[32];
	uint64_t send_ctr, recv_ctr;
	int64_t deadline_ms; /* absolute CLOCK_MONOTONIC milliseconds, zero selects a fresh per-frame budget */
};

int xp_handshake_until(struct xp_session *, int fd, int initiator,
		       const unsigned char secret[32], const unsigned char responder[32],
		       const unsigned char workspace[16], int64_t deadline_ms);
int64_t xp_monotonic_ms(void);
int xp_pair_io(int fd, void *buf, size_t n, int writing, int64_t deadline);
int xp_send(struct xp_session *, const void *, size_t);
int xp_recv(struct xp_session *, void *, size_t, size_t *);

#endif
