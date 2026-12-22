/* SPDX-License-Identifier: GPL-2.0-only */
/* Portable RFC 8439 backend. */
#include "xfile/crypto/xfcrypto.h"
#include <string.h>

static uint32_t rotr32(uint32_t x, unsigned n)
{
	return (x >> n) | (x << (32 - n));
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
