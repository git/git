#!/usr/bin/env python3
"""Integration test of Unicode worktrees, in-place cache receipts, historical data and encrypted audit.

  cc -std=c99 -O2 -shared -fPIC xfile/{xfunicode,xfvault,xfaudit,xfcrypto}.c -o /tmp/libvault.so
  python3 contrib/xfile/tests/vault_portability.py /tmp/libvault.so
"""
import base64
import ctypes as c
import json
import os
import sys
import tempfile
import time
from pathlib import Path

C = c.CDLL(str(Path(sys.argv[1]).resolve()))
U = c.c_ubyte
u32, u64 = c.c_uint, c.c_uint64


class Ctx(c.Structure):
    _fields_=[('store',c.c_char_p),('root',c.c_char_p),('wrap',U*32),('transfer',c.c_void_p),('link',c.c_void_p)]


class Item(c.Structure):
    _fields_=[('path',c.c_char*4096),('share',U*16),('version',U*16),('owner',U*32),
              ('epoch',u64),('expires',u64),('bytes',u64),('kind',c.c_char),('received',c.c_int),
              ('materialized',c.c_int),('digest',U*32)]


class Event(c.Structure):
    _fields_=[('sequence',u64),('timestamp',u64),('epoch',u64),('operation',c.c_char*24),
              ('path',c.c_char*4096),('share',U*16),('version',U*16),('recipients',u32),
              ('delegates',u32),('changes',u32),('acl',(U*32)*64),('via',(U*32)*64)]


List = c.CFUNCTYPE(c.c_int,c.POINTER(Item),c.c_void_p)
Audit = c.CFUNCTYPE(c.c_int,c.POINTER(Event),c.c_void_p)
Guard = c.CFUNCTYPE(c.c_int,c.c_char_p,c.c_char,c.c_void_p)
permitted = Guard(lambda *_: 0)
P = c.POINTER(Ctx)
cptr = c.c_void_p
C.xv_add.argtypes = [P,c.c_char_p,cptr,c.c_size_t,c.c_int,u64,c.c_int,c.c_int]
C.xv_list.argtypes = [P,cptr,List,cptr]
C.xv_audit.argtypes = [P,Audit,cptr]
C.xv_del.argtypes = [P,c.c_char_p]
C.xv_gc.argtypes = [P]
C.xv_export.argtypes = [P,cptr,cptr,cptr,u64,c.POINTER(c.c_int),cptr]
C.xv_receive.argtypes = [P,cptr,c.POINTER(Item),cptr,c.c_int,c.c_int,Guard,cptr]
C.xv_apply_cached.argtypes = [P,c.POINTER(Item),c.c_int,Guard,cptr]


def ctx(base, name, wrap):
    store, root = base/f'{name}-vault',base/f'{name}-tree'
    store.mkdir(mode=0o700)
    root.mkdir()
    return Ctx(os.fsencode(store),os.fsencode(root),(U*32).from_buffer_copy(wrap),None), store, root


def items(ctx):
    found={}
    def collect(p,_):
        event=Item.from_buffer_copy(p.contents)
        found[event.path.decode()]=event
        return 0
    assert C.xv_list(c.byref(ctx),None,List(collect),None)==0
    return found


def events(ctx):
    found=[]
    def collect(p,_):
        found.append(Event.from_buffer_copy(p.contents))
        return 0
    assert C.xv_audit(c.byref(ctx),Audit(collect),None)==0
    return found


def add(ctx,path,acl=None,set_acl=True,expires=None):
    return C.xv_add(c.byref(ctx),path.encode(),acl,1 if acl else 0,int(set_acl),
                    expires or 0,expires is not None,0)


def recv(a,b,path,who,peer,sealed=False):
    it=items(a)[path]; fd=c.c_int(-1); key=(U*32)()
    assert C.xv_export(c.byref(a),peer,it.share,it.version,it.epoch,c.byref(fd),key)==0
    try:
        return C.xv_receive(c.byref(b),who,c.byref(it),key,fd.value,sealed,permitted,None)
    finally:
        os.close(fd.value)


with tempfile.TemporaryDirectory() as d:
    base=Path(d)
    a,vs,wa=ctx(base,'a',bytes(range(32)))
    b,vd,wb=ctx(base,'b',bytes(reversed(range(32))))
    legacy=json.loads(Path(__file__).with_name('dev1-vault.json').read_text())
    for name, blob in legacy['state'].items():
        target=vs/name
        target.write_bytes(base64.b64decode(blob))
        target.chmod(0o600)
    assert set(items(a))=={'資料','CONIN$'}
    (wa/'資料'/'空').mkdir(parents=True)
    (wa/'資料'/'A').write_bytes(b'public fixture\n')
    version=bytes(items(a)['資料'].version)
    assert not add(a,'資料')
    assert bytes(items(a)['資料'].version)==version and not events(a)
    assert add(a,'CONIN$')==2 and not C.xv_del(c.byref(a),b'CONIN$')
    assert events(a)[0].operation==b'unpublish' and events(a)[0].path==b'CONIN$'

    owner=(U*32)(7); peer=(U*32)(9)
    name='Δοκιμή-𠀀'
    folder=wa/name
    folder.mkdir()
    original = folder/'Café'
    competing = folder/'Cafe\u0301'
    original.write_text('revision one')
    try:
        with competing.open('x') as entry:
            entry.write('competing spelling')
    except FileExistsError:
        # Some filesystems treat NFC and NFD spellings as the same file.
        assert competing.samefile(original)
        print('SKIP distinct NFC/NFD entries on a normalization-insensitive filesystem')
    else:
        assert add(a,name,peer)==3
        competing.unlink()
    (folder/'👩\u200d🔬.step').write_text('private synthetic calibration')
    assert not add(a,name,peer)
    assert events(a)[-1].recipients==1 and bytes(events(a)[-1].acl[0])==bytes(peer)
    assert not recv(a,b,name,owner,peer,True)
    incoming=items(b)[name]
    obj=vd/('v-'+bytes(incoming.version).hex())
    inode=obj.stat().st_ino
    assert not C.xv_apply_cached(c.byref(b),c.byref(incoming),1,permitted,None)
    assert not (wb/name).exists() and obj.stat().st_ino==inode
    assert not C.xv_apply_cached(c.byref(b),c.byref(incoming),0,permitted,None)
    assert (wb/name/'Café').read_text()=='revision one' and obj.stat().st_ino==inode
    (wb/name/'Café').rename(wb/name/'Cafe\u0301')
    (folder/'Café').write_text('revision two')
    assert not add(a,name,peer) and not recv(a,b,name,owner,peer)
    assert (wb/name/'Café').read_text()=='revision two'

    (wa/'Straße').write_text('asset')
    (wb/'STRASSE').write_text('existing local edit')
    assert not add(a,'Straße',peer) and recv(a,b,'Straße',owner,peer)==3
    assert (wb/'STRASSE').read_text()=='existing local edit'
    assert not add(a,'Straße',peer,expires=int(time.time())-2) and not C.xv_gc(c.byref(a))
    assert events(a)[-1].operation==b'expire-gc'
    audit=(vs/'audit-events').read_bytes()
    for secret in (name.encode(),'Café'.encode(),bytes(peer),b'publish-version'):
        assert secret not in audit
    assert [e.operation for e in events(b)]==[b'receive-sealed',b'materialize',b'materialize']
    assert len({e.sequence for e in events(a)})==len(events(a))
    # Wrong expected owner digest cannot consume an already present valid blob.
    inc=items(b)[name]; inc.digest[0]^=1
    assert C.xv_apply_cached(c.byref(b),c.byref(inc),1,permitted,None)==6
    old=bytearray(audit); old[-1]^=1
    (vs/'audit-events').write_bytes(old)
    assert C.xv_audit(c.byref(a),Audit(lambda *_:0),None)==6
    assert add(a,name,None)==6 and items(a)[name].epoch>0

print('PASS old dev.1 records/immutable identity, Unicode share and NFD workspace update, collision refusal, in-place cache, encrypted policy/lifecycle audit and tamper refusal')
