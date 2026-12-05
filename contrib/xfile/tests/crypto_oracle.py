#!/usr/bin/env python3
"""Optional dev-only differential QA using Python cryptography as an oracle.

Usage: python3 tests/crypto_oracle.py /absolute/path/to/test-build-of-libxfcrypto.so
No Python libraries or external crypto libraries are linked to the product.
"""
import ctypes as ct
import hashlib
import hmac
import random
import sys
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import x25519
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

lib = ct.CDLL(sys.argv[1])
p, n = ct.c_void_p, ct.c_size_t

def declare(name, types, result):
    fn = getattr(lib, name)
    fn.argtypes = types
    fn.restype = result
    return fn

def buf(length):
    return ct.create_string_buffer(length)

digest = declare('xf_sha256', (p,n,p), None)
mac = declare('xf_hmac', (p,n,p,n,p), None)
derive = declare('xf_hkdf', (p,n,p,n,p,n,p,n), ct.c_int)
dh = declare('xf_x25519', (p,p,p), ct.c_int)
seal = declare('xf_seal', (p,p,p,n,p,n,p,p), ct.c_int)
unlock = declare('xf_open', (p,p,p,n,p,n,p,p), ct.c_int)
rng = random.Random(77488439)
lengths = [0, 1, 15, 16, 17, 31, 32, 55, 56, 63, 64, 65, 111, 112, 127, 128, 255, 256, 1024, 65535, 4194304]
lengths += [rng.randrange(1,4096) for _ in range(64)]

for size in lengths:
    key, nonce = rng.randbytes(32), rng.randbytes(12)
    msg, aad = rng.randbytes(size), rng.randbytes(rng.randrange(0,151))
    encrypted, tag, plain = buf(size), buf(16), buf(size)
    assert seal(key, nonce, aad, len(aad), msg, size, encrypted, tag) == 0
    assert encrypted.raw + tag.raw == ChaCha20Poly1305(key).encrypt(nonce, msg, aad)
    assert unlock(key, nonce, aad, len(aad), encrypted, size, tag, plain) == 0 and plain.raw == msg
    value = buf(32)
    digest(msg, size, value)
    assert value.raw == hashlib.sha256(msg).digest()
    hkey = rng.randbytes(rng.randrange(0,120))
    mac(hkey, len(hkey), msg, size, value)
    assert value.raw == hmac.digest(hkey, msg, 'sha256')
    length = rng.randrange(1,512)
    okm = buf(length)
    assert derive(aad, len(aad), msg, size, hkey, len(hkey), okm, length) == 0
    assert okm.raw == HKDF(algorithm=hashes.SHA256(), length=length, salt=aad, info=hkey).derive(msg)

for _ in range(128):
    private, public = rng.randbytes(32), rng.randbytes(32)
    shared = buf(32)
    expected = x25519.X25519PrivateKey.from_private_bytes(private).exchange(
        x25519.X25519PublicKey.from_public_bytes(public))
    assert dh(shared, private, public) == 0 and shared.raw == expected

print(f"ok: {len(lengths)} AEAD/SHA/HMAC/HKDF differential cases, 128 X25519 cases")
