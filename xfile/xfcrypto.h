/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_CRYPTO_H
#define XFILE_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

struct xf_sha256_ctx {
	uint32_t state[8];
	uint64_t bytes;
	unsigned char buf[64];
};

void xf_sha256_init(struct xf_sha256_ctx *ctx);
void xf_sha256_update(struct xf_sha256_ctx *ctx, const void *data, size_t len);
void xf_sha256_final(struct xf_sha256_ctx *ctx, unsigned char out[32]);
void xf_sha256(const void *data, size_t len, unsigned char out[32]);
void xf_hmac(const unsigned char *key, size_t keylen, const void *in,
	     size_t len, unsigned char out[32]);
int xf_hkdf(const void *salt, size_t saltlen, const void *ikm, size_t ikmlen,
	    const void *info, size_t infolen, void *out, size_t outlen);
int xf_x25519(unsigned char out[32], const unsigned char scalar[32],
	      const unsigned char point[32]);
void xf_public(unsigned char out[32], const unsigned char scalar[32]);

/* AEAD returns 0 on success, -1 on failure. Plaintext and ciphertext
 * may coincide exactly. Opening a rejected record does not write plaintext.
 * All other buffers (including the separate tag) should be disjoint.
 * Non-repetition of the (key, nonce) pair is the responsibility of the caller. */
int xf_seal(const unsigned char key[32], const unsigned char nonce[12],
	    const void *ad, size_t adlen, const void *plain, size_t len,
	    void *cipher, unsigned char tag[16]);
int xf_open(const unsigned char key[32], const unsigned char nonce[12],
	    const void *ad, size_t adlen, const void *cipher, size_t len,
	    const unsigned char tag[16], void *plain);
int xf_random(void *out, size_t len);
void xf_wipe(void *data, size_t len);

#endif
