"""Test-only independent Noise IK peer. Uses Python cryptography as an oracle.

Usage: python3 noise_interop.py /path/to/lib-xfnoise-test.so
Build that test .so from xfnoise.c and xfcrypto.c with -shared -fPIC.
"""
import ctypes as c
import hashlib
import hmac
import os
import socket
import struct
import sys
from threading import Thread

from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

lib = c.CDLL(sys.argv[1])
class Session(c.Structure):
    _fields_ = [('fd', c.c_int), ('send', c.c_ubyte*32), ('recv', c.c_ubyte*32),
                ('remote', c.c_ubyte*32), ('send_ctr', c.c_uint64), ('recv_ctr', c.c_uint64),
                ('deadline_ms', c.c_int64)]
lib.xp_handshake.argtypes = [c.POINTER(Session), c.c_int, c.c_int, c.c_char_p, c.c_char_p, c.c_char_p]
lib.xp_recv.argtypes = [c.POINTER(Session), c.c_void_p, c.c_size_t, c.POINTER(c.c_size_t)]
lib.xp_send.argtypes = [c.POINTER(Session), c.c_void_p, c.c_size_t]

def dh(sk, pk):
    return X25519PrivateKey.from_private_bytes(sk).exchange(X25519PublicKey.from_public_bytes(pk))
def pub(k):
    return X25519PrivateKey.from_private_bytes(k).public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
def digest(data):
    return hashlib.sha256(data).digest()
def hkdf(salt, data):
    tmp = hmac.digest(salt, data, "sha256")
    k1 = hmac.digest(tmp, b"\x01", "sha256")
    return k1, hmac.digest(tmp, k1 + b"\x02", "sha256")
def recvn(sock, n):
    out = bytearray()
    while len(out)<n:
        data=sock.recv(n-len(out))
        if not data:
            raise EOFError()
        out.extend(data)
    return bytes(out)
def get(sock):
    return recvn(sock, struct.unpack('>H', recvn(sock,2))[0])
def put(sock, m):
    sock.sendall(struct.pack('>H',len(m))+m)
def reference(sock, initiator, own, other, workspace):
    protocol=b"Noise_IK_25519_ChaChaPoly_SHA256"
    h = protocol.ljust(32, b'\x00') if len(protocol)<=32 else digest(protocol)
    ck=h
    def mix(data):
        nonlocal h
        h=digest(h+data)
    def crypt(data, key, enc):
        ad=h
        aead=ChaCha20Poly1305(key)
        if enc:
            wire=aead.encrypt(bytes(12),data,ad);mix(wire);return wire
        mix(data)
        return aead.decrypt(bytes(12),data,ad)
    mix(b"xfile/3 peer"+workspace)
    mix(other if initiator else pub(own))
    eph=os.urandom(32)
    if initiator:
        e=pub(eph);mix(e)
        ck,k=hkdf(ck,dh(eph,other)); enc_s=crypt(pub(own),k,True)
        ck,k=hkdf(ck,dh(own,other)); tag=crypt(b"",k,True)
        put(sock,e+enc_s+tag)
        reply=get(sock);assert len(reply)==48
        e=reply[:32];mix(e)
        ck,k=hkdf(ck,dh(eph,e))
        ck,k=hkdf(ck,dh(own,e)); assert crypt(reply[32:],k,False)==b""
    else:
        first=get(sock);assert len(first)==96
        e=first[:32];mix(e)
        ck,k=hkdf(ck,dh(own,e)); ip=crypt(first[32:80],k,False)
        assert ip==other
        ck,k=hkdf(ck,dh(own,ip)); assert crypt(first[80:],k,False)==b""
        ep=pub(eph);mix(ep)
        ck,k=hkdf(ck,dh(eph,e))
        ck,k=hkdf(ck,dh(eph,ip)); put(sock,ep+crypt(b"",k,True))
    tx,rx=hkdf(ck,b"")
    return (tx,rx) if initiator else (rx,tx)
def run(initiator, bad):
    a,b=socket.socketpair();a.setblocking(True);b.settimeout(3)
    sk,other=os.urandom(32),os.urandom(32)
    wk=os.urandom(16)
    cs=Session()
    result=[]
    def cside():
        rc=lib.xp_handshake(c.byref(cs),a.fileno(),initiator,sk,pub(other),wk)
        result.append(rc)
        if rc: return
        assert bytes(cs.remote)==pub(other)
        msg=c.create_string_buffer(100);n=c.c_size_t()
        result.append(lib.xp_recv(c.byref(cs),msg,100,c.byref(n)))
        if not result[-1]:
            assert msg.raw[:n.value]==b'hello'
            result.append(lib.xp_send(c.byref(cs),b'world',5))
    t=Thread(target=cside);t.start()
    try:
        tx,rx=reference(b,not initiator,other,pub(sk),wk)
        wire=bytearray(ChaCha20Poly1305(tx).encrypt(bytes(12),b'hello',b''))
        if bad: wire[-1] ^= 1
        put(b,wire)
        if not bad:
            assert ChaCha20Poly1305(rx).decrypt(bytes(12),get(b),b'')==b'world'
    finally:
        t.join(4);a.close();b.close()
    assert result == ([0,6] if bad else [0,0,0]), result
for role in (False,True):
    for tamper in (False,True):
        run(role,tamper)
print("PASS: both Noise IK roles interoperated with independent oracle; transport-tag tampering rejected in both directions")
