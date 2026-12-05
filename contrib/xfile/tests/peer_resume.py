#!/usr/bin/env python3
"""Exercise interrupted owner transfer, proven resume, corrupt-cache fallback and IPv6.
Test-only local TCP forwarder counts bytes and simulates a disconnected cable.
"""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import selectors
import socket
import subprocess
import sys
import tempfile
import threading
import time

from e2e import digest, loopback_port, write_private

class Link:
    def __init__(self, target):
        self.target = target
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen()
        self.port = self.listener.getsockname()[1]
        self.listener.settimeout(.15)
        self.shutdown = threading.Event()
        self.limit = None
        self.pause = None
        self.paused = threading.Event()
        self.resume = threading.Event()
        self.rx = 0
        self.thread = threading.Thread(target=self.run)
        self.thread.start()

    def run(self):
        while not self.shutdown.is_set():
            try:
                client, _ = self.listener.accept()
            except TimeoutError:
                continue
            except OSError:
                return
            try:
                with client, socket.create_connection(('127.0.0.1', self.target), .5) as server:
                    self.copy(client, server)
            except OSError:
                pass

    def copy(self, client, server):
        with selectors.DefaultSelector() as mux:
            mux.register(client, selectors.EVENT_READ, server)
            mux.register(server, selectors.EVENT_READ, client)
            while not self.shutdown.is_set():
                for key, _ in mux.select(.15):
                    data = key.fileobj.recv(65536)
                    if not data: return
                    if key.fileobj is server:
                        if self.pause is not None and self.rx+len(data) >= self.pause:
                            self.paused.set()
                            if not self.resume.wait(8): return
                            self.pause = None
                        if self.limit is not None and self.rx+len(data) >= self.limit:
                            return
                        self.rx += len(data)
                    key.data.sendall(data)

    def close(self):
        self.shutdown.set()
        self.listener.close()
        self.thread.join(5)

def main(git,base):
    roots, envs, pubs, states, profiles = {}, {}, {}, {}, {}
    def call(i,*args,rc=0):
        r = subprocess.run([git,'-C',str(roots[i]),*map(str,args)], env=envs[i], capture_output=True,
                           encoding='utf-8', timeout=90)
        assert r.returncode==rc, (args,r.returncode,r.stderr[-800:])
        return r.stdout.strip()
    ports = {i: loopback_port() for i in 'ABS'}
    proxy = Link(ports['A'])
    workspace = os.urandom(16).hex()
    for i in 'ABS':
        root=roots[i]=base/('root-'+i)
        root.mkdir()
        subprocess.run([git,'init','-q',str(root)], check=True)
        state=states[i]=base/('state-'+i)
        state.mkdir(mode=0o700)
        key=base/('unlock-'+i)
        write_private(key,os.urandom(32))
        envs[i]={**os.environ,'XFILE_HOME':str(state),'XFILE_UNLOCK_FILE':str(key)}
        pubs[i]=call(i,'xfile--service','identity','init')
    def config(i,listen,peers):
        p=base/f'profile-{i}-{time.monotonic_ns()}'
        body=[f'workspace {workspace}',f'name {i}',f'root {roots[i]}',f'listen {listen}']
        body.extend(f'peer {j} {pubs[j]} {ep}' for j,ep in peers.items())
        write_private(p, ('\n'.join(body)+'\n').encode())
        call(i,'xfile--service','config','import','--file',p)
    def start(i,ip):
        p=subprocess.Popen([git,'-C',str(roots[i]),'xfile--service','run','--role=peer'],
                           env=envs[i],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        for _ in range(100):
            if p.poll() is not None: raise RuntimeError('server startup failed')
            try:
                with socket.create_connection((ip,ports[i]),.1): break
            except OSError: time.sleep(.03)
        else: raise RuntimeError('server listening timeout')
        return p

    proc=[]
    try:
        for i in 'AS':
            config(i,'tcp:127.0.0.1:'+str(ports[i]),{'B':f'tcp:127.0.0.1:{ports["B"]}'})
        config('B',f'tcp:127.0.0.1:{ports["B"]}',{'A':f'tcp:127.0.0.1:{proxy.port}','S':f'tcp:127.0.0.1:{ports["S"]}'})
        for i in 'AS': proc.append(start(i,'127.0.0.1'))
        src=roots['A']/'part.step'
        size=16*1024*1024
        for run in (0,1):
            src.write_bytes(hashlib.shake_256(f'xfile resume sample {run}'.encode()).digest(size))
            call('A','xfile','add','--to=B','--',src.name)
            proxy.rx=0
            proxy.limit=5*1024*1024
            call('B','xfile','clone','--host=A','--file='+src.name,rc=6)
            cache=list(states['B'].rglob('*.part'))
            assert len(cache)==1 and cache[0].stat().st_size>4*1024*1024,cache
            offset=cache[0].stat().st_size
            if run:
                with cache[0].open('r+b') as f:
                    f.seek(15); original=f.read(1); f.seek(15); f.write(bytes([original[0]^1]))
            proxy.rx=0
            proxy.limit=None
            call('B','xfile','clone','--host=A','--file='+src.name)
            assert digest(src)==digest(roots['B']/src.name)
            assert not list(states['B'].rglob('*.part'))
            if not run: assert size-offset <=proxy.rx < size-offset+262144, (size,offset,proxy.rx)
            else: assert size <= proxy.rx < size+262144, proxy.rx
            print(json.dumps({'case':'corrupt-prefix-full-retry' if run else 'same-version-resume',
                              'file_bytes':size,'saved_bytes':offset,'retry_wire_bytes':proxy.rx,'sha256':digest(src)}))
        # The data transfer owns no Git index lock. Cancel the queued item
        # while its body is delayed, then prove it cannot revive on completion.
        new = roots['A']/'cancelled.step'
        new.write_bytes(src.read_bytes())
        call('A','xfile','add','--to=B','--',new.name)
        proxy.rx=0;proxy.pause=2*1024*1024
        task=subprocess.Popen([git,'-C',str(roots['B']),'xfile','clone','--host=A','--file='+new.name],
                              env=envs['B'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        try:
            assert proxy.paused.wait(5)
            (roots['B']/'ordinary.c').write_text('int main(void){ return 0; }')
            call('B','add','--','ordinary.c')
            call('B','-c','user.name=Fixture','-c','user.email=fixture@example.invalid','commit','-qm','code')
            call('B','xfile','del','--',new.name)
        finally:
            proxy.resume.set()
        assert task.wait(12)==5
        assert not (roots['B']/new.name).exists()
        proxy.rx=0;proxy.limit=2*1024*1024
        call('B','xfile','clone','--host=A','--file='+new.name,rc=6)
        parts=list(states['B'].rglob('*.part'));assert len(parts)==1
        ancient=time.time()-86410;os.utime(parts[0],(ancient,ancient))
        call('B','xfile--service','gc')
        assert not list(states['B'].rglob('*.part'))
        proxy.limit=None
        print(json.dumps({'case':'concurrent-code-commit-withdrawal-and-partial-gc','status':'pass'}))
        (roots['S']/src.name).write_bytes(b'S explicit material')
        call('S','xfile','add','--to=B','--',src.name)
        call('B','xfile','clone','--file='+src.name,rc=8)
        call('B','xfile','clone','--host=127.0.0.1','--file='+src.name,rc=8)
        proc[-1].terminate();proc[-1].wait(5)
        with socket.socket(socket.AF_INET6) as probe:
            probe.bind(('::1',0)); ports['S']=probe.getsockname()[1]
        config('S',f'tcp:[::1]:{ports["S"]}',{'B':f'tcp:127.0.0.1:{ports["B"]}'})
        config('B',f'tcp:127.0.0.1:{ports["B"]}',{'S':f'tcp:[::1]:{ports["S"]}'})
        proc.append(start('S','::1'))
        call('B','xfile','clone','--host=::1','--file='+src.name,rc=3)
        assert digest(src)==digest(roots['B']/src.name)
        print(json.dumps({'case':'alias-and-shared-IP-ambiguity-ipv6-cross-owner-conflict','status':'pass'}))
    finally:
        proxy.close()
        for p in proc:
            if p.poll() is None: p.terminate()
        for p in proc:
            with contextlib.suppress(subprocess.TimeoutExpired): p.wait(3)

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='xf-resume-') as d:
        main(str(Path(sys.argv[1]).resolve()),Path(d).resolve())
