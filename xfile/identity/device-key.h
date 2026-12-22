/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_DEVICE_KEY_H
#define XFILE_DEVICE_KEY_H

#include <stdint.h>

struct xp_device_key;
struct xp_session;

/*
 * Only Identity reads and owns the long-lived device secret. On failure
 * *out is NULL. Workers borrow a read-only handle until they have joined.
 * A child forked after unlock releases its own inherited copy before exit.
 */
int xp_device_open(struct xp_device_key **out);
void xp_device_close(struct xp_device_key *key);
void xp_device_public(unsigned char out[32], const struct xp_device_key *key);
void xp_device_lease_id(const struct xp_device_key *key, unsigned char out[32]);
int xp_device_shared(unsigned char out[32], const struct xp_device_key *key,
		     const unsigned char peer[32]);
int xp_device_handshake(struct xp_session *session, int fd, int initiator,
			const struct xp_device_key *key,
			const unsigned char responder[32],
			const unsigned char workspace[16], int64_t deadline_ms);

#endif
