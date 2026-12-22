/* SPDX-License-Identifier: GPL-2.0-only */
/* Optional RFC 8439 backend, private to the device process. */
#include "xfile/crypto/xfcrypto.h"
#include <limits.h>
#include <string.h>
#include <openssl/evp.h>

#if OPENSSL_VERSION_NUMBER < 0x30000000L
#error XFile requires OpenSSL 3 or later for the EVP backend
#endif

static int aead(const unsigned char key[32], const unsigned char nonce[12],
		const void *ad, size_t adlen, const void *in, size_t len,
		void *out, unsigned char tag[16], int encrypt)
{
	EVP_CIPHER_CTX *ctx;
	unsigned char *tmp;
	int n = 0, final, rc = -1;

	if (len > INT_MAX || adlen > INT_MAX)
		return -1;
	ctx = EVP_CIPHER_CTX_new();
	if (!ctx)
		return -1;
	/* Keep unverified bytes private, including for in-place opens. */
	tmp = OPENSSL_malloc(len + EVP_MAX_BLOCK_LENGTH);
	if (!tmp ||
	    EVP_CipherInit_ex(ctx, EVP_chacha20_poly1305(), NULL, key, nonce, encrypt) != 1 ||
	    (!encrypt && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, tag) != 1))
		goto out;
	if (adlen && EVP_CipherUpdate(ctx, NULL, &n, ad, (int)adlen) != 1)
		goto out;
	n = 0;
	if ((len && EVP_CipherUpdate(ctx, tmp, &n, in, (int)len) != 1) ||
	    EVP_CipherFinal_ex(ctx, tmp + n, &final) != 1 ||
	    (size_t)n + final != len ||
	    (encrypt && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, tag) != 1))
		goto out;
	if (len)
		memcpy(out, tmp, len);
	rc = 0;
out:
	OPENSSL_clear_free(tmp, len + EVP_MAX_BLOCK_LENGTH);
	EVP_CIPHER_CTX_free(ctx);
	return rc;
}

int xf_seal(const unsigned char key[32], const unsigned char nonce[12],
	    const void *ad, size_t adlen, const void *plain, size_t len,
	    void *cipher, unsigned char tag[16])
{
	return aead(key, nonce, ad, adlen, plain, len, cipher, tag, 1);
}

int xf_open(const unsigned char key[32], const unsigned char nonce[12],
	    const void *ad, size_t adlen, const void *cipher, size_t len,
	    const unsigned char tag[16], void *plain)
{
	unsigned char expected[16];

	memcpy(expected, tag, sizeof(expected));
	return aead(key, nonce, ad, adlen, cipher, len, plain, expected, 0);
}
