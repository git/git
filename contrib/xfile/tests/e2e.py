#!/usr/bin/env python3
"""Acceptance fixture for a Git binary with native XFile. Python stdlib only.

  python3 tests/e2e.py /path/to/patched/git [--large] [--unix]

Each run creates a bare origin, three independent clones, three paired
identities and fresh private vaults. All data, including the synthetic 212 MiB
asset, is generated locally. JSON lines are suitable for release evidence.
"""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import socket
import subprocess
import tempfile
import time


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def evidence(case, **fields):
    print(json.dumps(dict(case=case, **fields), sort_keys=True), flush=True)


def write_private(path, content):
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, 'wb') as f:
        f.write(content)


def loopback_port():
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]


def digest(path):
    sha256 = hashlib.sha256()

    with path.open('rb') as f:
        while True:
            block = f.read(1024 * 1024)
            if not block:
                break
            sha256.update(block)

    return sha256.hexdigest()


def write_large(path):
    marker = b'xfile distinct test block, not production CAD'
    hashes = set()
    whole = hashlib.sha256()
    with path.open('wb') as f:
        for i in range(53):
            block = hashlib.shake_256(marker + i.to_bytes(2,'big')).digest(4*1024*1024)
            f.write(block)
            whole.update(block)
            hashes.add(hashlib.sha256(block).digest())
    check(len(hashes) == 53, 'all 53 blocks must be different')
    return whole.hexdigest()


def suite(git, base, large=False, unix=False, extra=None):
    clean_env = {k: v for k,v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_'))}
    clean_env.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
                     GIT_TERMINAL_PROMPT='0', LC_ALL='C',
                     GIT_AUTHOR_NAME='Fixture', GIT_COMMITTER_NAME='Fixture',
                     GIT_AUTHOR_EMAIL='fixture@example.invalid', GIT_COMMITTER_EMAIL='fixture@example.invalid')
    # Use matching helpers when running directly from a Git build tree.
    build_dir = Path(git).parent
    if (build_dir/'git-rev-list').is_file():
        clean_env['GIT_EXEC_PATH'] = str(build_dir)
    if (build_dir/'templates'/'blt').is_dir():
        clean_env['GIT_TEMPLATE_DIR'] = str(build_dir/'templates'/'blt')
    clean_env['PATH'] = str(build_dir) + os.pathsep + clean_env.get('PATH','')
    roots, envs, keys, stores, endpoints = {}, {}, {}, {}, {}
    origin = base / 'origin.git'

    def run(args, *, repo=base, env=clean_env, code=0):
        result = subprocess.run([git, '-C', str(repo), *map(str,args)], env=env,
                                capture_output=True, text=True, timeout=300)
        if result.returncode != code:
            raise RuntimeError(f'{args}: rc {result.returncode}, expected {code}\n'
                               f'stdout={result.stdout[-1000:]} stderr={result.stderr[-1000:]}')
        return result.stdout

    def device(name, *args, code=0):
        return run(args, repo=roots[name], env=envs[name], code=code)

    def available(name):
        return {x['path'] for x in json.loads(device(name, 'xfile','list','--available','--json'))}

    def snapshot():
        refs = run(['for-each-ref','--format=%(refname) %(objectname)'], repo=origin)
        ids = run(['cat-file','--batch-all-objects','--batch-check=%(objectname)'],repo=origin)
        return refs, tuple(sorted(ids.splitlines()))

    run(['init','--bare','-q','--initial-branch=main',origin])
    seed=base/'seed'
    run(['init','-q','--initial-branch=main',seed])
    (seed/'README').write_text('ordinary project file\n')
    run(['add','README'],repo=seed)
    run(['commit','-qm','ordinary tracked content'],repo=seed)
    run(['push','-q',origin,'main'],repo=seed)
    for name in ('A','B','C'):
        roots[name] = base/f'checkout-{name}'
        run(['clone','--quiet','--no-local',origin,roots[name]])
        state=base/f'state-{name}'
        state.mkdir(mode=0o700)
        unlock=base/f'unlock-{name}'
        write_private(unlock,os.urandom(32))
        envs[name]=dict(clean_env, XFILE_HOME=str(state),XFILE_UNLOCK_FILE=str(unlock))
        stores[name]=state
        endpoints[name]=f'unix:{state}/peer.sock' if unix else f'tcp:127.0.0.1:{loopback_port()}'
        keys[name] = device(name, 'xfile--service','identity','init').strip()
        check(re.fullmatch(r'[a-f0-9]{64}', keys[name]), 'identity must be one public key')
    check(len(set(keys.values()))==3, 'fixture must isolate identities')
    workspace=os.urandom(16).hex()
    for name, peers in [('A',('B','C')),('B',('A',)),('C',('A',))]:
        profile=base/f'profile-{name}'
        lines = [f'workspace {workspace}',f'name {name}',f'root {roots[name]}',f'listen {endpoints[name]}']
        lines += [f'peer {p} {keys[p]} {endpoints[p]}' for p in peers]
        write_private(profile, ('\n'.join(lines)+'\n').encode())
        device(name,'xfile--service','config','check','--file',profile)
        device(name,'xfile--service','config','import','--file',profile)
    before = snapshot()
    evidence('setup', os=platform.system(), machine=platform.machine(), transport='unix' if unix else 'loopback_tcp',
             version=run(['--version']).strip(), origin_objects=len(before[1]))
    work = roots['A']
    secret='private-assembly.txt'
    area='calibration'
    marker='XFCONFIDENTIAL-42af91cd-c0cc-45e2'
    (work/secret).write_text(marker)
    (work/area/'empty').mkdir(parents=True)
    (work/area/'values.ini').write_text('offset = 1.75\n')
    device('A','xfile','add','--to=B','--',secret)
    device('A','xfile','add','--to=C','--ttl=24h','--',area)
    device('A','check-ignore','-q','--',secret)
    device('A','check-ignore','-q','--',area)
    for file in stores['A'].rglob('*'):
        if file.is_file():
            data=file.read_bytes()
            check(marker.encode() not in data and secret.encode() not in data and
                  b'values.ini' not in data, 'unexpected plaintext in application state')
    with open(base/'peer.log','w') as server_log:
        server=subprocess.Popen([git,'-C',str(roots['A']),'xfile--service','run','--role=peer'],
                                env=envs['A'],stdout=server_log,stderr=subprocess.STDOUT,start_new_session=True)
        try:
            for _ in range(100):
                if server.poll() is not None:
                    raise RuntimeError('server stopped: '+(base/'peer.log').read_text())
                try:
                    if unix:
                        probe=socket.socket(socket.AF_UNIX,socket.SOCK_STREAM)
                        address=endpoints['A'][5:]
                    else:
                        probe=socket.socket()
                        address=('127.0.0.1',int(endpoints['A'].rsplit(':',1)[1]))
                    with contextlib.closing(probe):
                        probe.settimeout(.1); probe.connect(address)
                    break
                except OSError:
                    time.sleep(.05)
            else:
                raise RuntimeError('peer did not start')
            check(available('B')=={secret} and available('C')=={area},'recipient-specific visibility')
            device('C','xfile','clone','--host=A',f'--file={secret}',code=5)
            check(not (roots['C']/secret).exists(),'denied content materialized')
            device('B','xfile','clone','--host=A','--sealed-only',f'--file={secret}')
            check(not (roots['B']/secret).exists(),'sealed-only must keep worktree empty')
            device('B','xfile','clone','--host=A',f'--file={secret}')
            check((roots['B']/secret).read_text()==marker,'B received wrong file')
            device('B','check-ignore','-q','--',secret)
            device('C','xfile','clone','--host=A',f'--dir={area}')
            check((roots['C']/area/'values.ini').read_bytes()==(work/area/'values.ini').read_bytes() and
                  (roots['C']/area/'empty').is_dir(),'directory materialization and empty directory')
            evidence('acl-file-directory-sealed',status='pass')

            (roots['B']/secret).write_text(marker+'local edit')
            (work/secret).write_text(marker+'updated')
            device('A','xfile','add','--',secret)
            device('B','xfile','clone','--host=A',f'--file={secret}',code=3)
            check((roots['B']/secret).read_text()==marker+'local edit','dirty receiver overwritten')
            (roots['B']/secret).write_text(marker)
            device('B','xfile','clone','--host=A',f'--file={secret}')
            check((roots['B']/secret).read_text()==marker+'updated','version refresh')
            evidence('refresh-dirty-conflict',status='pass')

            # Controlled integrity fault in the writer's disposable private fixture.
            seen=set(stores['A'].rglob('v-*'))
            tamper_path='integrity-fixture.dat'
            (work/tamper_path).write_text(marker+'auth')
            device('A','xfile','add','--to=B','--',tamper_path)
            targets=set(stores['A'].rglob('v-*'))-seen
            check(len(targets)==1,'locate single synthetic version')
            candidate=targets.pop()
            valid=candidate.read_bytes()
            bad=bytearray(valid); bad[-1] ^= 1
            candidate.write_bytes(bad)
            try:
                device('B','xfile','clone','--host=A',f'--file={tamper_path}',code=6)
                check(not (roots['B']/tamper_path).exists(),'unauthenticated content published')
            finally:
                candidate.write_bytes(valid)
            device('B','xfile','clone','--host=A',f'--file={tamper_path}')
            check((roots['B']/tamper_path).read_bytes()==(work/tamper_path).read_bytes(),'retry after integrity failure')
            evidence('integrity-reject-and-retry',status='pass')

            if large:
                asset='synthetic-212MiB.step'
                expected=write_large(work/asset)
                started=time.monotonic()
                device('A','xfile','add','--to=B','--',asset)
                published=time.monotonic()-started
                started=time.monotonic()
                device('B','xfile','clone','--host=A',f'--file={asset}')
                elapsed=time.monotonic()-started
                check(digest(roots['B']/asset)==expected,'large transfer digest')
                check(asset not in available('C'),'large asset disclosed to C')
                evidence('cold-212MiB', bytes=53*4*1024*1024, distinct_blocks=53,
                         sha256=expected, publish_seconds=round(published,3), fetch_seconds=round(elapsed,3),
                         samples=1, real_lan=False)

            device('A','xfile','del','--',secret)
            check(secret not in available('B'),'withdrawn publication visible')
            device('B','xfile','clone','--host=A',f'--file={secret}',code=5)
            check((roots['B']/secret).read_text()==marker+'updated','withdraw destroyed delivered copy')
            device('A','xfile','clean')
            check(not available('B') and not available('C'),'clean left visible publications')
            device('A','check-ignore','-q','--',secret)
            evidence('withdraw-clean',status='pass')
            if extra:
                extra(git,base,roots,envs,keys,endpoints,workspace,device,server)
            for name in roots:
                device(name,'add','-A')
                device(name,'diff','--cached','--quiet')
                device(name,'push','--quiet','origin','main')
            check(snapshot()==before,'Git origin refs or object IDs changed')
            evidence('origin-refs-all-objects-unchanged',status='pass',objects=len(before[1]))
        finally:
            server.terminate()
            try:
                server.wait(timeout=4)
            except subprocess.TimeoutExpired:
                server.kill(); server.wait()


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git',type=Path)
    parser.add_argument('--large',action='store_true')
    parser.add_argument('--unix',action='store_true')
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='xf-e2e-') as tmp:
        suite(str(args.git.resolve()),Path(tmp).resolve(),args.large,args.unix)
