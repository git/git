/* SPDX-License-Identifier: GPL-2.0-only */
/* Known-answer tests: FIPS 180-4; RFC 4231 case 1; RFC 5869 A.1;
 * RFC 7748 section 6.1; RFC 8439 section 2.8.2. */
#include "xfcrypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(int condition, const char *label)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", label);
		exit(1);
	}
}

static size_t unhex(unsigned char *out, size_t cap, const char *s)
{
	size_t n = strlen(s)/2, i;
	check(strlen(s)%2 == 0 && n <= cap, "hex length");
	for (i = 0; i < n; i++) {
		unsigned v;
		check(sscanf(s + 2*i, "%2x", &v) == 1, "hex nibble");
		out[i] = (unsigned char)v;
	}
	return n;
}

static void expect_hex(const unsigned char *out, size_t len, const char *hex, const char *label)
{
	unsigned char expected[256];
	check(len == unhex(expected, sizeof(expected), hex) && !memcmp(out, expected, len), label);
}

static void test_hashes(void)
{
	unsigned char key[32], buf[64], salt[13], info[10], ikm[22], empty[1];
	struct xf_sha256_ctx h;
	unsigned i;
	xf_sha256("abc", 3, buf);
	expect_hex(buf, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 abc");
	xf_sha256(NULL, 0, buf);
	expect_hex(buf, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 empty");
	xf_sha256_init(&h);
	memset(buf, 'a', sizeof(buf));
	for (i = 0; i < 15625; i++)
		xf_sha256_update(&h, buf, 64);
	xf_sha256_final(&h, buf);
	expect_hex(buf, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "SHA-256 million a");
	memset(key, 0x0b, 20);
	xf_hmac(key, 20, "Hi There", 8, buf);
	expect_hex(buf, 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", "RFC4231 HMAC");
	memset(ikm, 0x0b, sizeof(ikm));
	for (i = 0; i < sizeof(salt); i++)
		salt[i] = (unsigned char)i;
	for (i = 0; i < sizeof(info); i++)
		info[i] = (unsigned char)(0xf0+i);
	check(!xf_hkdf(salt, sizeof(salt), ikm, sizeof(ikm), info, sizeof(info), buf, 42), "HKDF success");
	expect_hex(buf, 42, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865", "RFC5869 HKDF");
	check(xf_hkdf(NULL, 0, NULL, 0, NULL, 0, empty, 8161) < 0, "HKDF bound");
}

static void test_dh(void)
{
	unsigned char alice[32], bob[32], a_pub[32], b_pub[32], ab[32], ba[32];
	unsigned char low[32] = {0};
	unhex(alice, 32, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
	unhex(bob, 32, "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
	xf_public(a_pub, alice);
	xf_public(b_pub, bob);
	expect_hex(a_pub, 32, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", "Alice pub");
	expect_hex(b_pub, 32, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", "Bob pub");
	check(!xf_x25519(ab, alice, b_pub) && !xf_x25519(ba, bob, a_pub), "DH success");
	expect_hex(ab, 32, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", "RFC7748 secret");
	check(!memcmp(ab, ba, 32), "DH symmetry");
	check(xf_x25519(ab, alice, low) < 0, "low order rejected");
	low[0] = 1;
	check(xf_x25519(ab, alice, low) < 0, "unit point rejected");
	/* Set the ignored high bit of the peer coordinate. */
	b_pub[31] |= 128;
	check(!xf_x25519(ab, alice, b_pub) && !memcmp(ab, ba, 32), "high bit masked");
}

static void test_aead(void)
{
	static const char sample[] = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
	unsigned char key[32], nonce[12], ad[12], tag[16], ct[sizeof(sample)], original[sizeof(ct)], sentinel[sizeof(ct)];
	size_t i, n = sizeof(sample)-1;
	for (i = 0; i < 32; i++)
		key[i] = (unsigned char)(0x80+i);
	unhex(nonce, sizeof(nonce), "070000004041424344454647");
	unhex(ad, sizeof(ad), "50515253c0c1c2c3c4c5c6c7");
	check(!xf_seal(key, nonce, ad, sizeof(ad), sample, n, ct, tag), "seal success");
	expect_hex(ct, n, "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
			  "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
			  "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
			  "3ff4def08e4b7a9de576d26586cec64b6116", "RFC8439 ciphertext");
	expect_hex(tag, 16, "1ae10b594f09e26a7e902ecbd0600691", "RFC8439 tag");
	memcpy(original, ct, n);
	check(!xf_open(key, nonce, ad, sizeof(ad), ct, n, tag, ct), "open in place");
	check(!memcmp(ct, sample, n), "returned plaintext");
	memcpy(ct, sample, n);
	check(!xf_seal(key, nonce, ad, sizeof(ad), ct, n, ct, tag) && !memcmp(ct, original, n), "seal in place");
	memset(sentinel, 0xab, sizeof(sentinel));
	for (i = 0; i < 16; i++) {
		tag[i] ^= 0x80;
		check(xf_open(key, nonce, ad, sizeof(ad), ct, n, tag, sentinel) < 0, "modified tag rejected");
		tag[i] ^= 0x80;
	}
	ad[0] ^= 1;
	check(xf_open(key, nonce, ad, sizeof(ad), ct, n, tag, sentinel) < 0, "modified AAD rejected");
	ad[0] ^= 1; ct[42] ^= 1;
	check(xf_open(key, nonce, ad, sizeof(ad), ct, n, tag, sentinel) < 0, "modified ciphertext rejected");
	for (i = 0; i < sizeof(sentinel); i++)
		check(sentinel[i] == 0xab, "reject before writing plaintext");
	check(!xf_seal(key, nonce, NULL, 0, NULL, 0, NULL, tag), "empty seal");
	check(!xf_open(key, nonce, NULL, 0, NULL, 0, tag, NULL), "empty open");
}

int main(void)
{
	unsigned char a[32], b[32];
	test_hashes();
	test_dh();
	test_aead();
	check(!xf_random(a, sizeof(a)) && !xf_random(b, sizeof(b)) && memcmp(a, b, sizeof(a)), "OS randomness smoke");
	puts("ok: SHA-256, HMAC, HKDF, X25519, ChaCha20-Poly1305, OS randomness");
	return 0;
}
