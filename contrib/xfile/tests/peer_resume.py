#!/usr/bin/env python3
"""Exercise four actual network streams, sparse verified resume, hot cache and IPv6.
Test-only local TCP forwarder counts bytes and simulates a disconnected cable.
"""
import contextlib
import fcntl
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
        self.lock = threading.Lock()
        self.workers = []
        self.active = 0
        self.peak = 0
        self.thread = threading.Thread(target=self.run)
        self.thread.start()

    def run(self):
        while not self.shutdown.is_set():
            try:
                client, _ = self.listener.accept()
            except (socket.timeout, TimeoutError):
                continue
            except OSError:
                return
            worker = threading.Thread(target=self.forward, args=(client,))
            self.workers.append(worker)
            worker.start()

    def forward(self, client):
        with self.lock:
            self.active += 1
            self.peak = max(self.peak, self.active)
        try:
            with client, socket.create_connection(('127.0.0.1', self.target), .5) as server:
                self.copy(client, server)
        except OSError:
            pass
        finally:
            with self.lock:
                self.active -= 1

    def copy(self, client, server):
        lane_bytes = 0
        with selectors.DefaultSelector() as mux:
            mux.register(client, selectors.EVENT_READ, server)
            mux.register(server, selectors.EVENT_READ, client)
            while not self.shutdown.is_set():
                for key, _ in mux.select(.15):
                    data = key.fileobj.recv(65536)
                    if not data: return
                    if key.fileobj is server:
                        lane_bytes += len(data)
                        with self.lock:
                            should_pause = self.pause is not None and lane_bytes >= self.pause
                            if self.limit is not None and lane_bytes >= self.limit:
                                # A single failed stream creates holes among completed
                                # non-neighboring data ranges in the persisted map.
                                self.limit = None
                                return
                            self.rx += len(data)
                        if should_pause:
                            self.paused.set()
                            if not self.resume.wait(20): return
                            self.pause = None
                    key.data.sendall(data)

    def close(self):
        self.shutdown.set()
        self.listener.close()
        self.thread.join(5)
        for w in self.workers:
            w.join(5)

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
            proxy.rx = 0
            proxy.limit = 1 * 1024 * 1024
            call('B','xfile','clone','--host=A','--file='+src.name,rc=6)
            cache = list(states['B'].rglob('*.part'))
            maps = list(states['B'].rglob('*.bits'))
            assert len(cache) == len(maps) == 1 and proxy.peak >= 4, (cache, maps, proxy.peak)
            size_on_disk = cache[0].stat().st_size
            records = maps[0].read_bytes()
            blocksize = 4 * 1024 * 1024
            blocks = (size_on_disk + blocksize - 1) // blocksize
            assert len(records) == (blocks + 7) // 8 + blocks * 64
            ready = [b for b in range(blocks) if records[b//8] & (1 << (b % 8))]
            assert 1 < len(ready) < blocks and ready != list(range(len(ready))), ready
            if run:
                damaged = ready.pop(0)
                with cache[0].open('r+b') as f:
                    f.seek(damaged * blocksize + 15)
                    original = f.read(1)
                    f.seek(-1, 1)
                    f.write(bytes([original[0] ^ 1]))
            reusable = sum(min(blocksize, size_on_disk - b * blocksize) for b in ready)
            proxy.rx = 0
            call('B','xfile','clone','--host=A','--file='+src.name)
            assert digest(src) == digest(roots['B']/src.name)
            assert not list(states['B'].rglob('*.part')) and not list(states['B'].rglob('*.bits'))
            expected = size_on_disk - reusable
            assert expected <= proxy.rx < expected + 262144, (expected, reusable, proxy.rx)
            print(json.dumps({'case':'sparse-resume-selective-repair' if run else 'sparse-multilane-resume',
                              'simultaneous_connections':proxy.peak, 'reused_blocks':ready,
                              'reused_ciphertext':reusable, 'retry_wire_bytes':proxy.rx, 'sha256':digest(src)}))
            proxy.rx = 0
            call('B','xfile','clone','--host=A','--file='+src.name)
            assert proxy.rx < 16384, proxy.rx
            print(json.dumps({'case':'online-verified-cache','logical_bytes':size,'wire_bytes':proxy.rx}))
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
        ancient=time.time()-86410
        for cached in parts + list(states['B'].rglob('*.bits')):
            os.utime(cached, (ancient, ancient))
        call('B','xfile--service','gc')
        assert not list(states['B'].rglob('*.part')) and not list(states['B'].rglob('*.bits'))
        proxy.limit=None
        print(json.dumps({'case':'concurrent-code-commit-withdrawal-and-partial-gc','status':'pass'}))
        # Hold two four-lane fetches on the wire. Independent Git invocations
        # must share the same device budget; policy changes apply in flight.
        cap_names = ['one.step','two.step','third.step']
        for name in cap_names:
            (roots['A']/name).write_bytes(src.read_bytes())
            call('A','xfile','add','--to=B','--',name)
        def held_slots(who):
            held = 0
            for path in states[who].glob('stream-*.lock'):
                with path.open('rb') as slot:
                    try:
                        fcntl.flock(slot, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    except BlockingIOError:
                        held += 1
            return held
        def fetch(name):
            return subprocess.Popen([git,'-C',str(roots['B']),'xfile','clone',
                                     '--host=A','--file='+name],env=envs['B'],
                                    stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        proxy.rx = 0
        proxy.pause = 65536
        proxy.paused.clear()
        proxy.resume.clear()
        jobs = [fetch(name) for name in cap_names[:2]]
        try:
            deadline = time.monotonic() + 10
            while (held_slots('A'), held_slots('B')) != (8, 8):
                if time.monotonic() >= deadline:
                    raise AssertionError('two fetches did not occupy the eight device slots')
                time.sleep(.03)
            call('B','xfile','clone','--host=A','--file='+cap_names[2],rc=5)
            call('A','xfile','del','--',cap_names[1])
        finally:
            proxy.resume.set()
        assert [job.wait(25) for job in jobs] == [0, 5]
        assert digest(roots['B']/cap_names[0]) == digest(src)
        assert not (roots['B']/cap_names[1]).exists() and not (roots['B']/cap_names[2]).exists()
        call('B','xfile','clone','--host=A','--file='+cap_names[2])
        print(json.dumps({'case':'eight-shared-device-slots-inflight-owner-withdrawal',
                          'concurrent_items':2, 'observed_slots_per_device':8, 'third_retry':'pass'}))
        (roots['S']/src.name).write_bytes(b'S explicit material')
        call('S','xfile','add','--to=B','--',src.name)
        call('B','xfile','clone','--file='+src.name,rc=8)
        call('B','xfile','clone','--host=127.0.0.1','--file='+src.name,rc=8)
        print(json.dumps({
            'case': 'alias-and-shared-IP-ambiguity',
            'status': 'pass'
        }))

        try:
            with socket.socket(socket.AF_INET6) as probe:
                probe.bind(('::1', 0))
                ipv6_port = probe.getsockname()[1]

        except OSError as exc:
            import errno

            if exc.errno not in (
                errno.EADDRNOTAVAIL,
                errno.EAFNOSUPPORT,
                errno.EPROTONOSUPPORT
            ):
                raise

            call('B', 'xfile', 'clone',
                 '--host=S', '--file='+src.name, rc=3)

            assert digest(src) == digest(roots['B']/src.name)

            print(json.dumps({
                'case': 'ipv4-cross-owner-conflict',
                'status': 'pass'
            }))

            print(json.dumps({
                'case': 'ipv6-cross-owner-conflict',
                'status': 'skip',
                'reason': str(exc)
            }))

        else:
            proc[-1].terminate()
            proc[-1].wait(5)
            ports['S'] = ipv6_port

            config('S', f'tcp:[::1]:{ports["S"]}',
                   {'B': f'tcp:127.0.0.1:{ports["B"]}'})

            config('B', f'tcp:127.0.0.1:{ports["B"]}',
                   {'S': f'tcp:[::1]:{ports["S"]}'})

            proc.append(start('S', '::1'))

            call('B', 'xfile', 'clone',
                 '--host=::1', '--file='+src.name, rc=3)

            assert digest(src) == digest(roots['B']/src.name)

            print(json.dumps({
                'case': 'ipv6-cross-owner-conflict',
                'status': 'pass'
            }))
    finally:
        proxy.close()
        for p in proc:
            if p.poll() is None: p.terminate()
        for p in proc:
            with contextlib.suppress(subprocess.TimeoutExpired): p.wait(3)

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='xf-resume-') as d:
        main(str(Path(sys.argv[1]).resolve()),Path(d).resolve())
