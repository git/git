#!/usr/bin/env python3
"""Tests real multicast discovery on the explicitly selected loopback interface."""
import contextlib
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

from e2e import loopback_port,write_private

def run(git,root):
    ports={n:loopback_port() for n in 'ABCF'}
    pubs,envs,dirs={}, {}, {}
    wk=os.urandom(16).hex()
    def cli(n,*cmd,rc=0):
        p=subprocess.run([git,'-C',str(dirs[n]),*cmd],env=envs[n],stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE,encoding='utf8',timeout=20)
        assert p.returncode==rc,(cmd,p.returncode,p.stdout,p.stderr)
        return p.stdout.strip()
    for n in ports:
        dirs[n]=root/n;dirs[n].mkdir()
        subprocess.run([git,'init','-q',str(dirs[n])],check=True)
        key=root/f'key-{n}';write_private(key,os.urandom(32))
        state=root/f'state-{n}';state.mkdir(mode=0o700)
        envs[n]={**os.environ,'XFILE_HOME':str(state),'XFILE_UNLOCK_FILE':str(key)}
        pubs[n]=cli(n,'xfile--service','identity','init')
    def config(n,selection=None):
        ownws=wk if n!='F' else os.urandom(16).hex()
        lines=[f'workspace {ownws}',f'name {n}',f'root {dirs[n]}',
               f'listen tcp:127.0.0.1:{ports[n]}','discovery 127.0.0.1']
        peers=selection if selection is not None else ('ACF' if n=='B' else 'B')
        lines.extend(f'peer {k} {pubs[k]} lan:auto' for k in peers)
        profile=root/f'profile-{n}-{time.monotonic_ns()}'
        write_private(profile, ('\n'.join(lines)+'\n').encode())
        cli(n,'xfile--service','config','import','--file',profile)
    for n in ports: config(n)
    processes=[]
    try:
        for n in 'ACF':
            path=f'private-{n}.txt'
            (dirs[n]/path).write_text(f'private for B from {n}')
            cli(n,'xfile','add','--to=B','--',path)
            proc=subprocess.Popen([git,'-C',str(dirs[n]),'xfile--service','run','--role=peer'],env=envs[n])
            processes.append(proc)
            for _ in range(100):
                if proc.poll() is not None: raise RuntimeError(f'{n} could not start')
                try:
                    with socket.create_connection(('127.0.0.1',ports[n]),.1): break
                except OSError:time.sleep(.03)
            else: raise RuntimeError(f'{n} did not listen')
        # A passive query sees 20-byte version/nonce/port responses; no identity,
        # workspace or path in the clear. No device receives extra payload bytes.
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as s:
            s.bind(('127.0.0.1',0))
            s.setsockopt(socket.IPPROTO_IP,socket.IP_MULTICAST_IF,socket.inet_aton('127.0.0.1'))
            s.setsockopt(socket.IPPROTO_IP,socket.IP_MULTICAST_TTL,1)
            s.settimeout(2)
            nonce=os.urandom(14)
            s.sendto(b'XF\x03Q'+nonce+bytes(2),('239.255.43.71',42319))
            replies=set()
            for _ in range(3):
                data,_=s.recvfrom(1024)
                assert data[:18]==b'XF\x03A'+nonce and len(data)==20
                replies.add(int.from_bytes(data[-2:],'big'))
            assert replies=={ports[n] for n in 'ACF'}
        available=json.loads(cli('B','xfile','list','--available','--json'))
        assert {(v['host'],v['path']) for v in available}=={(n,f'private-{n}.txt') for n in 'AC'}
        cli('B','xfile','clone',rc=8)
        cli('B','xfile','clone','--host=A','--file=private-A.txt')
        cli('B','xfile','clone','--host=127.0.0.1','--file=private-C.txt',rc=8)
        config('B',selection='C')
        cli('B','xfile','clone','--host=127.0.0.1','--file=private-C.txt')
        assert (dirs['B']/'private-C.txt').read_text()=='private for B from C'
        assert not (dirs['B']/'private-F.txt').exists()
        print(json.dumps({'case':'multicast-discovery-loopback','udp_bytes_per_response':20,
                          'responders':3,'authorized_servers':['A','C'],
                          'mismatched_workspace_filtered':True,'explicit_alias_and_numeric_host':True}))
    finally:
        for p in processes: p.terminate()
        for p in processes:
            with contextlib.suppress(subprocess.TimeoutExpired): p.wait(5)

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='xf-lan-') as folder:
        run(str(Path(sys.argv[1]).resolve()),Path(folder).resolve())
