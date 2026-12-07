#!/usr/bin/env python3
"""Development-only independent decoder for the encrypted vault manifest.

Build the C test library from xfvault.c and xfcrypto.c using -fPIC -shared,
then pass its absolute path to this test. No Python module is used by XFile.
"""
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF


def derived(key, salt, label):
    return HKDF(algorithm=hashes.SHA256(), length=32, salt=salt, info=label).derive(key)


class Context(ct.Structure):
    _fields_ = [('store', ct.c_char_p), ('root', ct.c_char_p), ('wrap', ct.c_ubyte * 32),
                ('transfer', ct.c_void_p), ('link', ct.c_void_p)]


vault = ct.CDLL(sys.argv[1])
vault.xv_add.argtypes = (ct.POINTER(Context), ct.c_char_p, ct.c_void_p, ct.c_size_t,
                         ct.c_int, ct.c_uint64, ct.c_int, ct.c_int)
vault.xv_add.restype = ct.c_int
with TemporaryDirectory() as temp:
    store, root = Path(temp) / 'private-store', Path(temp) / 'working'
    store.mkdir(mode=0o700)
    part = root / '标定'
    (part / '空').mkdir(parents=True)
    model = os.urandom(4 * 1024**2 + 517)
    phrase = b"private synthetic calibration contents"
    (part / '模型.step').write_bytes(model)
    (part / '值.txt').write_bytes(phrase)
    wrap = bytes(range(32))
    ctx = Context(os.fsencode(store), os.fsencode(root), (ct.c_ubyte * 32).from_buffer_copy(wrap))
    assert vault.xv_add(ct.byref(ctx), '标定'.encode(), None, 0, 0, 0, 0, 0) == 0
    metadata = next(store.glob('m-*'))
    packed = metadata.read_bytes()
    local = ChaCha20Poly1305(derived(wrap, packed[:32], b'Git XFile private item metadata v1'))
    record = local.decrypt(bytes(12), packed[32:], metadata.name.encode())
    assert record[:4] == b'XVM2'
    share, version, content_key, digest = record[4:20], record[20:36], record[96:128], record[128:160]
    framed = (store / f'v-{version.hex()}').read_bytes()
    assert phrase not in framed + packed and '模型.step'.encode() not in framed + packed
    header = share + version
    cache = {}
    json_data = bytearray()
    tail, seq = 0, 0
    stable = hashlib.sha256()
    while tail < len(framed):
        frame, n = framed[tail:tail+1], int.from_bytes(framed[tail+1:tail+5], 'big')
        payload = framed[tail+5:tail+5+n+16]
        epoch = seq.to_bytes(8, 'big')
        ad = b'\x01' + header + frame + epoch + n.to_bytes(4, 'big') + b'XFO1'
        nonce = bytes(4) + epoch
        label = b'XFile:v1:contents' if frame == b'B' else b'XFile:v1:manifest'
        plain = ChaCha20Poly1305(derived(content_key, header, label)).decrypt(nonce, payload, ad)
        if frame in (b'E', b'B'):
            stable.update(frame + len(plain).to_bytes(4, 'big') + plain)
        if frame == b'B':
            cache[hashlib.sha256(payload).hexdigest()] = plain
        if frame == b'M':
            json_data.extend(plain)
        if frame == b'Z':
            assert digest == stable.digest() == plain
        seq, tail = seq + 1, tail + len(payload) + 5
    doc = json.loads(json_data)
    assert json_data == json.dumps(doc, ensure_ascii=False, sort_keys=True, separators=(',', ':')).encode()
    assert doc['v'] == 1 and doc['kind'] == 'directory' and doc['rootName'] == '标定'
    assert {e['path'] for e in doc['entries']} == {'', '空', '模型.step', '值.txt'}
    files = {e['path']: e for e in doc['entries'] if e['type'] == 'file'}
    for name, expected in [('模型.step', model), ('值.txt', phrase)]:
        entry = files[name]
        assert entry['size'] == len(expected) and entry['sha256'] == hashlib.sha256(expected).hexdigest()
        restored = bytearray()
        for block in entry['blocks']:
            raw = cache[block['cipherSha256']]
            assert block['sha256'] == hashlib.sha256(raw).hexdigest() and block['size'] == len(raw)
            restored.extend(raw)
        assert restored == expected
    assert len(files['模型.step']['blocks']) == 2
print('vault independent oracle: JSON canonical UTF-8, 4 entries, 3 encrypted chunks, full-file, block and ciphertext SHA-256 verified')
