#!/usr/bin/env python3
"""Exercise explicit deputy data supply, key issuance, revocation and denial.

python3 tests/delegate.py /path/to/git [--wait-ttl]
"""
import argparse
import json
import socket
import subprocess
import tempfile
import time
from pathlib import Path
from e2e import suite, evidence, check, write_private


def extra(git,base,roots,envs,keys,endpoints,workspace,device,owner_server):
    for name in ('B','C'):
        peers=tuple(p for p in roots if p!=name)
        fresh=base/f'grant-profile-{name}'
        lines=[f'workspace {workspace}',f'name {name}',f'root {roots[name]}',f'listen {endpoints[name]}']
        lines += [f'peer {p} {keys[p]} {endpoints[p]}' for p in peers]
        write_private(fresh,('\n'.join(lines)+'\n').encode())
        device(name,'xfile--service','config','import','--file',fresh)

    doc='delegated.step'
    never='only-C.txt'
    offline='before-first-key.txt'
    for file in (doc,never,offline):
        (roots['A']/file).write_text('authenticated origin '+file)
    for file in (doc,offline):
        device('A','xfile','add','--to=B','--to=C','--serve-via=C','--',file)
    device('A','xfile','add','--to=C','--',never)
    device('C','xfile','clone','--host=A','--sealed-only')
    check(not (roots['C']/doc).exists(),'deputy did not need any materialized plaintext')

    def start(name):
        return subprocess.Popen([git,'-C',str(roots[name]),'xfile--service','run','--role=peer'],
                                env=envs[name],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)

    def wait_listener(name,process):
        for _ in range(100):
            check(process.poll() is None,'peer process died')
            try:
                with socket.create_connection(('127.0.0.1',int(endpoints[name].rsplit(':',1)[1])),timeout=.1):
                    return
            except OSError:
                time.sleep(.05)
        raise RuntimeError('peer failed to listen')

    def stop(process):
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill();process.wait()

    deputy=start('C')
    owner_again=None
    try:
        wait_listener('C',deputy)
        offers=json.loads(device('B','xfile','list','--available','--json'))
        check({e['host'] for e in offers if e['path']==doc}=={'A','C'},'both authenticated sources')
        check(not any(e['path']==never for e in offers),'nondelegated private file disclosed')
        device('B','xfile','clone',f'--file={doc}',code=8)
        device('B','xfile','clone','--host=127.0.0.1',f'--file={doc}',code=8)
        device('B','xfile','clone','--host=C',f'--file={doc}')
        check((roots['B']/doc).read_text()==(roots['A']/doc).read_text(),'deputy transfer')
        evidence('delegate-key-from-owner-ciphertext-from-selected-host',status='pass')

        # Refresh both leases before disconnecting the owner. B has a prior key
        # for doc but never obtained the key for offline.
        json.loads(device('B','xfile','list','--available','--json'))
        stop(owner_server)
        device('B','xfile','clone','--host=C','--sealed-only',f'--file={doc}')
        device('B','xfile','clone','--host=C',f'--file={offline}',code=5)
        check(not (roots['B']/offline).exists(),'deputy issued a first content key')
        evidence('offline-lease-existing-key-only',status='pass')
        if args.wait_ttl:
            time.sleep(302)
            device('B','xfile','clone','--host=C','--sealed-only',f'--file={doc}',code=5)
            evidence('offline-lease-300s-expired',status='pass')
        owner_again=start('A')
        wait_listener('A',owner_again)
        device('A','xfile','add','--to=C','--serve-via=C','--',doc)
        device('B','xfile','clone','--host=C',f'--file={doc}',code=5)
        device('B','xfile','clone','--host=A',f'--file={doc}',code=5)
        check((roots['B']/doc).exists(),'revocation must retain prior working copy')
        evidence('online-revocation-owner-and-deputy',status='pass')
        device('A','xfile','clean')
        stop(owner_again)
        owner_again=None
        device('B','xfile','clone','--host=A',f'--file={doc}',code=5)
        evidence('observed-withdrawal-persists-after-source-disconnect',status='pass')
    finally:
        stop(deputy)
        if owner_again: stop(owner_again)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git',type=Path)
    parser.add_argument('--wait-ttl',action='store_true')
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='xf-grant-') as d:
        suite(str(args.git.resolve()),Path(d).resolve(),extra=extra)
