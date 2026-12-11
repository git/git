/* SPDX-License-Identifier: GPL-2.0-only */
/* Implementations of the algorithms specified by FIPS 180-4 and RFCs
 * 2104, 5869, 7748 and 8439. Byte encodings are independent of host endian.
 * No tables are indexed by secret values. */
#include "xfcrypto.h"

#include <limits.h>
#include <string.h>
#if defined(_WIN32)
# include <windows.h>
# include <bcrypt.h>
#elif defined(__linux__)
# include <errno.h>
# include <sys/random.h>
#else
# include <errno.h>
# include <fcntl.h>
# include <unistd.h>
#endif

void xf_wipe(void *data, size_t len)
{
	volatile unsigned char *p = data;
	while (len--)
		*p++ = 0;
}

int xf_random(void *out, size_t len)
{
	unsigned char *p = out;
	size_t left = len;
#if defined(_WIN32)
	while (left) {
		ULONG n = left > 65536 ? 65536 : (ULONG)left;
		if (BCryptGenRandom(NULL, p, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG))
			goto fail;
		left -= n;
		p += n;
	}
#elif defined(__linux__)
	while (left) {
		size_t chunk = left > 256 ? 256 : left;
		ssize_t n = getrandom(p, chunk, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			goto fail;
		p += n;
		left -= (size_t)n;
	}
#else
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		goto fail;
	while (left) {
		ssize_t n = read(fd, p, left > 256 ? 256 : left);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			goto fail;
		}
		p += n;
		left -= (size_t)n;
	}
	close(fd);
#endif
	return 0;
fail:
	xf_wipe(out, len);
	return -1;
}

static uint32_t read_be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t read_le32(const unsigned char *p)
{
	return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[1] << 8) | p[0];
}

static void write_le32(unsigned char *p, uint32_t x)
{
	unsigned i;
	for (i = 0; i < 4; i++)
		p[i] = (unsigned char)(x >> (8 * i));
}

static void write_le64(unsigned char *p, uint64_t x)
{
	write_le32(p, (uint32_t)x);
	write_le32(p + 4, (uint32_t)(x >> 32));
}

static uint32_t rotr32(uint32_t x, unsigned n)
{
	return (x >> n) | (x << (32 - n));
}

static const uint32_t sha_initial[8] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
	0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
};

static const uint32_t sha_round[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static void sha_block(struct xf_sha256_ctx *ctx, const unsigned char *block)
{
	uint32_t w[64], a = ctx->state[0], b = ctx->state[1], c = ctx->state[2],
			d = ctx->state[3], e = ctx->state[4], f = ctx->state[5],
			g = ctx->state[6], h = ctx->state[7];
	unsigned i;

	for (i = 0; i < 16; i++)
		w[i] = read_be32(block + 4 * i);
	for (; i < 64; i++) {
		uint32_t x = w[i - 15], y = w[i - 2];
		w[i] = w[i - 16] + (rotr32(x, 7) ^ rotr32(x, 18) ^ (x >> 3)) + w[i - 7] + (rotr32(y, 17) ^ rotr32(y, 19) ^ (y >> 10));
	}
	for (i = 0; i < 64; i++) {
		uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
		uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
		uint32_t t1 = h + s1 + ((e & f) ^ (~e & g)) + sha_round[i] + w[i];
		uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
	xf_wipe(w, sizeof(w));
}

void xf_sha256_init(struct xf_sha256_ctx *ctx)
{
	memset(ctx, 0, sizeof(*ctx));
	memcpy(ctx->state, sha_initial, sizeof(sha_initial));
}

void xf_sha256_update(struct xf_sha256_ctx *ctx, const void *data, size_t len)
{
	const unsigned char *p = data;
	size_t used = (size_t)(ctx->bytes % 64);
	ctx->bytes += len;
	while (len) {
		if (!used && len >= 64) {
			sha_block(ctx, p);
			p += 64;
			len -= 64;
		} else {
			size_t n = len < 64 - used ? len : 64 - used;
			memcpy(ctx->buf + used, p, n);
			p += n;
			len -= n;
			used += n;
			if (used == 64) {
				sha_block(ctx, ctx->buf);
				used = 0;
			}
		}
	}
}

void xf_sha256_final(struct xf_sha256_ctx *ctx, unsigned char out[32])
{
	unsigned char pad[128] = { 0x80 };
	size_t used = (size_t)(ctx->bytes % 64);
	size_t n = used < 56 ? 64 - used : 128 - used;
	uint64_t bits = ctx->bytes << 3;
	unsigned i;
	for (i = 0; i < 8; i++)
		pad[n - 1 - i] = (unsigned char)(bits >> (8 * i));
	xf_sha256_update(ctx, pad, n);
	for (i = 0; i < 32; i++)
		out[i] = (unsigned char)(ctx->state[i / 4] >> (24 - 8 * (i % 4)));
	xf_wipe(ctx, sizeof(*ctx));
}

void xf_sha256(const void *data, size_t len, unsigned char out[32])
{
	struct xf_sha256_ctx ctx;
	xf_sha256_init(&ctx);
	xf_sha256_update(&ctx, data, len);
	xf_sha256_final(&ctx, out);
}

struct hmac_ctx {
	struct xf_sha256_ctx inner, outer;
};

static void hmac_init(struct hmac_ctx *h, const unsigned char *key, size_t len)
{
	unsigned char pad[64] = { 0 };
	size_t i;
	if (len > 64)
		xf_sha256(key, len, pad);
	else if (len)
		memcpy(pad, key, len);
	for (i = 0; i < 64; i++)
		pad[i] ^= 0x36;
	xf_sha256_init(&h->inner);
	xf_sha256_update(&h->inner, pad, 64);
	for (i = 0; i < 64; i++)
		pad[i] ^= 0x36 ^ 0x5c;
	xf_sha256_init(&h->outer);
	xf_sha256_update(&h->outer, pad, 64);
	xf_wipe(pad, sizeof(pad));
}

static void hmac_final(struct hmac_ctx *h, unsigned char out[32])
{
	unsigned char digest[32];
	xf_sha256_final(&h->inner, digest);
	xf_sha256_update(&h->outer, digest, 32);
	xf_sha256_final(&h->outer, out);
	xf_wipe(digest, sizeof(digest));
}

void xf_hmac(const unsigned char *key, size_t keylen, const void *in,
	     size_t len, unsigned char out[32])
{
	struct hmac_ctx h;
	hmac_init(&h, key, keylen);
	xf_sha256_update(&h.inner, in, len);
	hmac_final(&h, out);
}

int xf_hkdf(const void *salt, size_t saltlen, const void *ikm, size_t ikmlen,
	    const void *info, size_t infolen, void *out, size_t outlen)
{
	unsigned char prk[32], block[32] = { 0 }, index = 1, *p = out;
	size_t previous = 0;
	if (outlen > 255 * sizeof(block))
		return -1;
	xf_hmac(salt, saltlen, ikm, ikmlen, prk);
	while (outlen) {
		struct hmac_ctx h;
		size_t n = outlen < 32 ? outlen : 32;
		hmac_init(&h, prk, 32);
		xf_sha256_update(&h.inner, block, previous);
		xf_sha256_update(&h.inner, info, infolen);
		xf_sha256_update(&h.inner, &index, 1);
		hmac_final(&h, block);
		memcpy(p, block, n);
		p += n;
		outlen -= n;
		previous = 32;
		index++;
	}
	xf_wipe(prk, sizeof(prk));
	xf_wipe(block, sizeof(block));
	return 0;
}

/* GF(2^255-19), represented in unsigned 16-bit limbs with a 15-bit
 * most significant limb. The 32-bit limbs leave space for additions. */
typedef uint32_t field[16];

static void field_reduce(field out, uint64_t v[16])
{
	unsigned pass, i;
	/* A product limb is < 2^42 after folding 2^256 = 38. The first
	 * pass reduces that bound; the next passes propagate a carry through
	 * a run of 0xffff limbs and settle the final wraparound. */
	for (pass = 0; pass < 4; pass++) {
		for (i = 0; i < 15; i++) {
			v[i + 1] += v[i] >> 16;
			v[i] &= 65535;
		}
		v[0] += 19 * (v[15] >> 15);
		v[15] &= 32767;
	}
	for (i = 0; i < 16; i++)
		out[i] = (uint32_t)v[i];
}

static void field_add(field out, const field a, const field b)
{
	uint64_t v[16];
	unsigned i;
	for (i = 0; i < 16; i++)
		v[i] = a[i] + b[i];
	field_reduce(out, v);
}

static void field_sub(field out, const field a, const field b)
{
	uint64_t v[16];
	unsigned i;
	/* Add twice the modulus limbwise before subtracting. */
	for (i = 0; i < 16; i++) {
		unsigned limb = i == 0 ? 65517 : i == 15 ? 32767 :
							   65535;
		v[i] = a[i] + 2 * limb - b[i];
	}
	field_reduce(out, v);
}

static void field_mul(field out, const field a, const field b)
{
	uint64_t wide[31] = { 0 };
	unsigned i, j;
	for (i = 0; i < 16; i++)
		for (j = 0; j < 16; j++)
			wide[i + j] += (uint64_t)a[i] * b[j];
	for (i = 16; i < 31; i++)
		wide[i - 16] += wide[i] * 38;
	field_reduce(out, wide);
	xf_wipe(wide, sizeof(wide));
}

static void field_swap(field a, field b, uint32_t bit)
{
	unsigned i;
	uint32_t mask = 0U - bit;
	for (i = 0; i < 16; i++) {
		uint32_t flip = mask & (a[i] ^ b[i]);
		a[i] ^= flip;
		b[i] ^= flip;
	}
}

static void field_encode(unsigned char out[32], const field a)
{
	field reduced;
	uint32_t carry = 19, mask;
	unsigned i;
	/* Select a-p exactly when a+19 crosses bit 255. */
	for (i = 0; i < 16; i++) {
		uint32_t v = a[i] + carry;
		unsigned width = i == 15 ? 15 : 16;
		reduced[i] = v & ((1U << width) - 1);
		carry = v >> width;
	}
	mask = 0U - carry;
	for (i = 0; i < 16; i++) {
		uint32_t limb = (reduced[i] & mask) | (a[i] & ~mask);
		out[2 * i] = (unsigned char)limb;
		out[2 * i + 1] = (unsigned char)(limb >> 8);
	}
	xf_wipe(reduced, sizeof(reduced));
}

int xf_x25519(unsigned char out[32], const unsigned char scalar[32],
	      const unsigned char point[32])
{
	static const field a24 = { 121665 % 65536, 121665 / 65536 };
	struct {
		field u, x2, z2, x3, z3, a, aa, b, bb, e, c, d, da, cb;
		unsigned char k[32];
	} s = { 0 };
	int bitpos;
	unsigned i, swap = 0, nonzero = 0;
	memcpy(s.k, scalar, 32);
	s.k[0] &= 248;
	s.k[31] = (s.k[31] & 127) | 64;
	for (i = 0; i < 16; i++)
		s.u[i] = point[2 * i] | ((uint32_t)point[2 * i + 1] << 8);
	s.u[15] &= 32767;
	s.x2[0] = 1;
	memcpy(s.x3, s.u, sizeof(field));
	s.z3[0] = 1;
	/* Montgomery ladder. All private scalar bits follow the same path. */
	for (bitpos = 254; bitpos >= 0; bitpos--) {
		unsigned bit = (s.k[bitpos / 8] >> (bitpos % 8)) & 1U;
		field_swap(s.x2, s.x3, swap ^ bit);
		field_swap(s.z2, s.z3, swap ^ bit);
		swap = bit;
		field_add(s.a, s.x2, s.z2);
		field_mul(s.aa, s.a, s.a);
		field_sub(s.b, s.x2, s.z2);
		field_mul(s.bb, s.b, s.b);
		field_sub(s.e, s.aa, s.bb);
		field_add(s.c, s.x3, s.z3);
		field_sub(s.d, s.x3, s.z3);
		field_mul(s.da, s.d, s.a);
		field_mul(s.cb, s.c, s.b);
		field_add(s.a, s.da, s.cb);
		field_mul(s.x3, s.a, s.a);
		field_sub(s.a, s.da, s.cb);
		field_mul(s.a, s.a, s.a);
		field_mul(s.z3, s.u, s.a);
		field_mul(s.x2, s.aa, s.bb);
		field_mul(s.a, a24, s.e);
		field_add(s.a, s.aa, s.a);
		field_mul(s.z2, s.e, s.a);
	}
	field_swap(s.x2, s.x3, swap);
	field_swap(s.z2, s.z3, swap);
	memset(s.a, 0, sizeof(field));
	s.a[0] = 1;
	/* Fermat inversion, public exponent p-2 = 2^255-21; low byte 0xeb. */
	for (bitpos = 254; bitpos >= 0; bitpos--) {
		field_mul(s.a, s.a, s.a);
		if (bitpos >= 8 || ((0xebU >> bitpos) & 1))
			field_mul(s.a, s.a, s.z2);
	}
	field_mul(s.a, s.a, s.x2);
	field_encode(out, s.a);
	for (i = 0; i < 32; i++)
		nonzero |= out[i];
	xf_wipe(&s, sizeof(s));
	return nonzero ? 0 : -1;
}

void xf_public(unsigned char out[32], const unsigned char scalar[32])
{
	static const unsigned char base[32] = { 9 };
	(void)xf_x25519(out, scalar, base);
}

/* The 20-round IETF ChaCha permutation, counter word 12. */
static void chacha_quarter(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
	*a += *b;
	*d = rotr32(*d ^ *a, 16);
	*c += *d;
	*b = rotr32(*b ^ *c, 20);
	*a += *b;
	*d = rotr32(*d ^ *a, 24);
	*c += *d;
	*b = rotr32(*b ^ *c, 25);
}

static void chacha_block(const unsigned char key[32], const unsigned char nonce[12],
			 uint32_t counter, unsigned char out[64])
{
	uint32_t start[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 }, w[16];
	unsigned i;
	for (i = 0; i < 8; i++)
		start[4 + i] = read_le32(key + 4 * i);
	start[12] = counter;
	for (i = 0; i < 3; i++)
		start[13 + i] = read_le32(nonce + 4 * i);
	memcpy(w, start, sizeof(w));
	for (i = 0; i < 10; i++) {
		unsigned j;
		for (j = 0; j < 4; j++)
			chacha_quarter(&w[j], &w[4 + j], &w[8 + j], &w[12 + j]);
		for (j = 0; j < 4; j++)
			chacha_quarter(&w[j], &w[4 + (j + 1) % 4], &w[8 + (j + 2) % 4], &w[12 + (j + 3) % 4]);
	}
	for (i = 0; i < 16; i++)
		write_le32(out + 4 * i, w[i] + start[i]);
	xf_wipe(start, sizeof(start));
	xf_wipe(w, sizeof(w));
}

static void chacha_encrypt(const unsigned char key[32], const unsigned char nonce[12],
			   const unsigned char *in, size_t len, unsigned char *out)
{
	unsigned char stream[64];
	uint32_t counter = 1;
	while (len) {
		size_t i, n = len < sizeof(stream) ? len : sizeof(stream);
		chacha_block(key, nonce, counter++, stream);
		for (i = 0; i < n; i++)
			out[i] = in[i] ^ stream[i];
		out += n;
		in += n;
		len -= n;
	}
	xf_wipe(stream, sizeof(stream));
}

#define POLY_MASK ((1U << 26) - 1)
struct poly_state {
	uint32_t h[5], r[5];
};

static void poly_digits(uint32_t limbs[5], const unsigned char bytes[16])
{
	limbs[0] = read_le32(bytes) & POLY_MASK;
	limbs[1] = (read_le32(bytes + 3) >> 2) & POLY_MASK;
	limbs[2] = (read_le32(bytes + 6) >> 4) & POLY_MASK;
	limbs[3] = (read_le32(bytes + 9) >> 6) & POLY_MASK;
	limbs[4] = read_le32(bytes + 12) >> 8;
}

static void poly_full(struct poly_state *s, const unsigned char block[16])
{
	uint32_t m[5];
	uint64_t v[5] = { 0 };
	unsigned i, j, pass;
	poly_digits(m, block);
	m[4] += 1U << 24; /* implicit 1 at bit 128 for each full block */
	for (i = 0; i < 5; i++)
		m[i] += s->h[i];
	for (i = 0; i < 5; i++)
		for (j = 0; j < 5; j++) {
			unsigned k = i + j;
			uint64_t product = (uint64_t)m[i] * s->r[j];
			if (k >= 5)
				v[k - 5] += 5 * product;
			else
				v[k] += product;
		}
	/* 2^130 = 5 mod p. Products fit in 59 bits. */
	for (pass = 0; pass < 3; pass++) {
		for (i = 0; i < 4; i++) {
			v[i + 1] += v[i] >> 26;
			v[i] &= POLY_MASK;
		}
		v[0] += (v[4] >> 26) * 5;
		v[4] &= POLY_MASK;
	}
	for (i = 0; i < 5; i++)
		s->h[i] = (uint32_t)v[i];
	xf_wipe(v, sizeof(v));
}

static void poly_padded(struct poly_state *s, const unsigned char *data, size_t len)
{
	while (len >= 16) {
		poly_full(s, data);
		data += 16;
		len -= 16;
	}
	if (len) {
		unsigned char tail[16] = { 0 };
		memcpy(tail, data, len);
		poly_full(s, tail);
	}
}

static void aead_tag(const unsigned char key[32], const unsigned char nonce[12],
		     const void *ad, size_t adlen, const void *ct, size_t len,
		     unsigned char tag[16])
{
	unsigned char k[64], sizes[16];
	struct poly_state s = { { 0 }, { 0 } };
	uint32_t g[5], packed[4], carry = 5, mask;
	uint64_t word = 0;
	unsigned i;

	chacha_block(key, nonce, 0, k);
	k[3] &= 15;
	k[7] &= 15;
	k[11] &= 15;
	k[15] &= 15;
	k[4] &= 252;
	k[8] &= 252;
	k[12] &= 252;
	poly_digits(s.r, k);
	poly_padded(&s, ad, adlen);
	poly_padded(&s, ct, len);
	write_le64(sizes, adlen);
	write_le64(sizes + 8, len);
	poly_full(&s, sizes);
	for (i = 0; i < 5; i++) {
		uint32_t d = s.h[i] + carry;
		g[i] = d & POLY_MASK;
		carry = d >> 26;
	}
	mask = 0U - carry;
	for (i = 0; i < 5; i++)
		s.h[i] = (mask & g[i]) | (~mask & s.h[i]);
	packed[0] = s.h[0] | s.h[1] << 26;
	packed[1] = s.h[1] >> 6 | s.h[2] << 20;
	packed[2] = s.h[2] >> 12 | s.h[3] << 14;
	packed[3] = s.h[3] >> 18 | s.h[4] << 8;
	for (i = 0; i < 4; i++) {
		word = (word >> 32) + (uint64_t)packed[i] + read_le32(k + 16 + 4 * i);
		write_le32(tag + 4 * i, (uint32_t)word);
	}
	xf_wipe(k, sizeof(k));
	xf_wipe(&s, sizeof(s));
	xf_wipe(packed, sizeof(packed));
	xf_wipe(g, sizeof(g));
}

int xf_seal(const unsigned char key[32], const unsigned char nonce[12],
	    const void *ad, size_t adlen, const void *plain, size_t len,
	    void *cipher, unsigned char tag[16])
{
#if SIZE_MAX > UINT64_C(64) * UINT32_MAX
	if (len > UINT64_C(64) * UINT32_MAX)
		return -1;
#endif
	chacha_encrypt(key, nonce, plain, len, cipher);
	aead_tag(key, nonce, ad, adlen, cipher, len, tag);
	return 0;
}

int xf_open(const unsigned char key[32], const unsigned char nonce[12],
	    const void *ad, size_t adlen, const void *cipher, size_t len,
	    const unsigned char tag[16], void *plain)
{
	unsigned char expected[16];
	unsigned i, diff = 0;
#if SIZE_MAX > UINT64_C(64) * UINT32_MAX
	if (len > UINT64_C(64) * UINT32_MAX)
		return -1;
#endif
	aead_tag(key, nonce, ad, adlen, cipher, len, expected);
	for (i = 0; i < 16; i++)
		diff |= tag[i] ^ expected[i];
	xf_wipe(expected, sizeof(expected));
	if (diff)
		return -1;
	chacha_encrypt(key, nonce, cipher, len, plain);
	return 0;
}
