/* Noise_IK_25519_ChaChaPoly_SHA256. The workspace binds the session to its
 * profile; at no point do we accept application data in a handshake message. */
#ifndef _POSIX_C_SOURCE
# define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
# define _DARWIN_C_SOURCE 1
#endif
#include "xfile/crypto/noise.h"
#include "xfile/crypto/xfcrypto.h"
#include <string.h>
#include <errno.h>
#include <sys/socket.h>
#include <time.h>
#include <poll.h>
#include <limits.h>
#ifndef MSG_NOSIGNAL
# define MSG_NOSIGNAL 0
#endif
struct handshake {
	unsigned char h[32], ck[32], key[32];
};
int64_t xp_monotonic_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return -1;
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int xp_pair_io(int fd, void *buf, size_t n, int writing, int64_t deadline)
{
	unsigned char *p = buf;
	while (n) {
		int flags = 0;
		ssize_t k;
		if (deadline) {
			struct pollfd pf = { fd, writing ? POLLOUT : POLLIN, 0 };
			int64_t now = xp_monotonic_ms(), left = deadline - now;
			int ready;
			if (now < 0 || left <= 0)
				return -1;
			ready = poll(&pf, 1, left > INT_MAX ? INT_MAX : (int)left);
			if (ready < 0 && errno == EINTR)
				continue;
			if (ready <= 0)
				return -1;
			if (!(pf.revents & pf.events))
				return (pf.revents & POLLHUP) ? XP_IO_CLOSED : -1;
			flags = MSG_DONTWAIT;
		}
		k = writing ? send(fd, p, n, flags | MSG_NOSIGNAL) : recv(fd, p, n, flags);
		if (deadline && k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			continue;
		if (k < 0 && errno == EINTR)
			continue;
		if (!k || (k < 0 && (errno == ECONNRESET || errno == EPIPE ||
				     errno == ENOTCONN)))
			return XP_IO_CLOSED;
		if (k < 0)
			return -1;
		p += k;
		n -= (size_t)k;
	}
	return 0;
}
/* A peer cannot extend a frame by trickling one byte per socket timeout.
 * An explicit invitation or control deadline already covers multiple frames. */
static int64_t frame_deadline(const struct xp_session *s)
{
	int64_t now;

	if (s->deadline_ms)
		return s->deadline_ms;
	now = xp_monotonic_ms();
	return now < 0 ? -1 : now + 15000;
}

static int session_io(struct xp_session *s, int rc)
{
	if (rc == XP_IO_CLOSED)
		s->disconnected = 1;
	return rc;
}

static int frame_out(struct xp_session *s, const void *msg, size_t n)
{
	unsigned char size[2] = { (unsigned char)(n >> 8), (unsigned char)n };
	int64_t deadline = frame_deadline(s);
	return session_io(s, xp_pair_io(s->fd, size, 2, 1, deadline)) ||
	       session_io(s, xp_pair_io(s->fd, (void *)msg, n, 1, deadline));
}
static int frame_in(struct xp_session *s, void *msg, size_t capacity, size_t *size)
{
	unsigned char h[2];
	int64_t deadline = frame_deadline(s);
	if (session_io(s, xp_pair_io(s->fd, h, 2, 0, deadline)))
		return -1;
	*size = ((size_t)h[0] << 8) | h[1];
	return *size > capacity || session_io(s, xp_pair_io(s->fd, msg, *size, 0, deadline));
}
/* Handshake mix inputs are bounded by the encrypted static key (48 bytes). */
static void mix_hash(struct handshake *s, const void *p, size_t len)
{
	unsigned char in[80];
	memcpy(in, s->h, 32);
	memcpy(in + 32, p, len);
	xf_sha256(in, 32 + len, s->h);
	xf_wipe(in, sizeof(in));
}
static int mix_dh(struct handshake *s, const unsigned char sk[32], const unsigned char pk[32])
{
	unsigned char dh[32], keys[64];
	int rc = xf_x25519(dh, sk, pk);
	if (!rc)
		rc = xf_hkdf(s->ck, 32, dh, 32, NULL, 0, keys, 64);
	if (!rc) {
		memcpy(s->ck, keys, 32);
		memcpy(s->key, keys + 32, 32);
	}
	xf_wipe(dh, 32);
	xf_wipe(keys, 64);
	return rc;
}
/* All handshake cipher operations immediately follow MixKey (nonce zero). */
static int handshake_crypt(struct handshake *h, int encrypt, unsigned char *wire,
			   unsigned char *clear, size_t len)
{
	unsigned char nonce[12] = { 0 };
	int rc = encrypt ? xf_seal(h->key, nonce, h->h, 32, clear, len, wire, wire + len) :
			   xf_open(h->key, nonce, h->h, 32, wire, len, wire + len, clear);
	if (!rc)
		mix_hash(h, wire, len + 16);
	return rc;
}
int xp_handshake_until(struct xp_session *s, int fd, int initiator, const unsigned char secret[32],
		 const unsigned char responder[32], const unsigned char workspace[16], int64_t deadline)
{
	static const char protocol[] = "Noise_IK_25519_ChaChaPoly_SHA256";
	static const char label[] = "xfile/3 peer";
	struct handshake h;
	unsigned char eph[32], ep[32], rem_ep[32], m[96], local[32], keys[64];
	unsigned char prologue[sizeof(label) - 1 + 16];
	size_t n;
	int rc = 6;
	memset(s, 0, sizeof(*s));
	s->fd = fd;
	s->deadline_ms = deadline ? deadline : frame_deadline(s);
	memcpy(prologue, label, sizeof(label) - 1);
	memcpy(prologue + sizeof(label) - 1, workspace, 16);
	memset(h.h, 0, 32);
	if (sizeof(protocol) - 1 <= 32)
		memcpy(h.h, protocol, sizeof(protocol) - 1);
	else
		xf_sha256(protocol, sizeof(protocol) - 1, h.h);
	memcpy(h.ck, h.h, 32);
	mix_hash(&h, prologue, sizeof(prologue));
	xf_public(local, secret);
	mix_hash(&h, initiator ? responder : local, 32);
	if (xf_random(eph, 32))
		goto done;
	xf_public(ep, eph);
	if (initiator) {
		memcpy(s->remote, responder, 32);
		memcpy(m, ep, 32);
		mix_hash(&h, ep, 32);
		if (mix_dh(&h, eph, responder) || handshake_crypt(&h, 1, m + 32, local, 32) ||
		    mix_dh(&h, secret, responder) || handshake_crypt(&h, 1, m + 80, NULL, 0) ||
		    frame_out(s, m, 96) || frame_in(s, m, 48, &n) || n != 48)
			goto done;
		memcpy(rem_ep, m, 32);
		mix_hash(&h, rem_ep, 32);
		if (mix_dh(&h, eph, rem_ep) || mix_dh(&h, secret, rem_ep) ||
		    handshake_crypt(&h, 0, m + 32, NULL, 0))
			goto done;
	} else {
		if (frame_in(s, m, 96, &n) || n != 96)
			goto done;
		memcpy(rem_ep, m, 32);
		mix_hash(&h, rem_ep, 32);
		if (mix_dh(&h, secret, rem_ep) || handshake_crypt(&h, 0, m + 32, s->remote, 32) ||
		    mix_dh(&h, secret, s->remote) || handshake_crypt(&h, 0, m + 80, NULL, 0))
			goto done;
		memcpy(m, ep, 32);
		mix_hash(&h, ep, 32);
		if (mix_dh(&h, eph, rem_ep) || mix_dh(&h, eph, s->remote) ||
		    handshake_crypt(&h, 1, m + 32, NULL, 0) || frame_out(s, m, 48))
			goto done;
	}
	if (xf_hkdf(h.ck, 32, NULL, 0, NULL, 0, keys, sizeof(keys)))
		goto done;
	memcpy(s->send_key, keys + (initiator ? 0 : 32), 32);
	memcpy(s->recv_key, keys + (initiator ? 32 : 0), 32);
	s->deadline_ms = deadline;
	rc = 0;
done:
	if (rc)
		xf_wipe(s, sizeof(*s));
	xf_wipe(&h, sizeof(h));
	xf_wipe(eph, 32);
	xf_wipe(keys, 64);
	return rc;
}

static void put_nonce(unsigned char nonce[12], uint64_t ctr)
{
	unsigned i;
	memset(nonce, 0, 4);
	for (i = 0; i < 8; ++i)
		nonce[i + 4] = (unsigned char)(ctr >> (i * 8));
}
int xp_send(struct xp_session *s, const void *data, size_t len)
{
	unsigned char nonce[12], wire[XP_FRAME + 1 + 16];
	int rc;
	if ((s->renew && session_io(s, s->renew(s->lease))) ||
	    len > XP_FRAME + 1 || s->send_ctr == UINT64_MAX)
		return 6;
	put_nonce(nonce, s->send_ctr++);
	rc = xf_seal(s->send_key, nonce, NULL, 0, data, len, wire, wire + len);
	if (!rc)
		rc = frame_out(s, wire, len + 16);
	return rc ? 6 : 0;
}
int xp_recv(struct xp_session *s, void *msg, size_t cap, size_t *len)
{
	unsigned char nonce[12], wire[XP_FRAME + 1 + 16];
	size_t n;
	if ((s->renew && session_io(s, s->renew(s->lease))) ||
	    frame_in(s, wire, sizeof(wire), &n) || n < 16 || n - 16 > cap ||
	    s->recv_ctr == UINT64_MAX)
		return 6;
	put_nonce(nonce, s->recv_ctr++);
	*len = n - 16;
	return xf_open(s->recv_key, nonce, NULL, 0, wire, n - 16, wire + n - 16, msg) ? 6 : 0;
}
