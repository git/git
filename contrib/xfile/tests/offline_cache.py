#!/usr/bin/env python3
"""Materialize a previously sealed local copy while its pinned owner is offline."""
import argparse
import tempfile
from pathlib import Path
from e2e import suite, evidence, check


def offline_recovery(git,base,roots,envs,keys,endpoints,workspace,device,server):
    name='offline-origin-controlled.bin'
    (roots['A']/name).write_bytes(b'preauthorized offline payload')
    device('A','xfile','add','--to=B','--',name)
    device('B','xfile','clone','--host=A','--sealed-only',f'--file={name}')
    check(not (roots['B']/name).exists(),'sealed-only')
    server.terminate()
    server.wait(timeout=4)
    device('B','xfile','clone','--sealed-only','--host=A',f'--file={name}')
    check(not (roots['B']/name).exists(),'offline sealed-only exposed plaintext')
    device('B','xfile','clone','--host=A',f'--file={name}')
    check((roots['B']/name).read_bytes()==(roots['A']/name).read_bytes(),'offline contents')
    device('B','check-ignore','-q','--',name)
    device('C','xfile','clone','--host=A',f'--file={name}',code=5)
    check(not (roots['C']/name).exists(),'C never had an entitlement')
    evidence('explicit-offline-materialization-already-enrolled-device-only',status='pass')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('git',type=Path)
    args=p.parse_args()
    with tempfile.TemporaryDirectory(prefix='xf-offline-') as d:
        suite(str(args.git.resolve()),Path(d).resolve(),extra=offline_recovery)
