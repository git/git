#!/usr/bin/env python3
"""Verify independent checkout bindings, protected identities, and Unix restart."""
import json
import os
from pathlib import Path
import subprocess
import sys
import socket
import time
import tempfile

def main(git,base):
    repos=[]
    for i in range(2):
        repo=base/f'project{i}';repo.mkdir();repos.append(repo)
        subprocess.run([git,'init','-q',str(repo)],check=True)
    os.umask(0o077)
    home=base/'device'
    unlock=base/'unlock'; unlock.write_bytes(os.urandom(32))
    env=dict(os.environ,XFILE_HOME=str(home),XFILE_UNLOCK_FILE=str(unlock))
    def cli(repo,*args,rc=0):
        v=subprocess.run([git,'-C',str(repo),*map(str,args)],capture_output=True,text=True,env=env)
        assert v.returncode==rc,(args,v.returncode,v.stderr)
        return v.stdout.strip()
    key=cli(repos[0],'xfile--service','identity','init')
    assert cli(repos[1],'xfile--service','identity','init')==key
    keypath=home/'identity';assert keypath.stat().st_mode&0o777==0o600
    wrong=base/'wrong-unlock';wrong.write_bytes(os.urandom(32))
    env['XFILE_UNLOCK_FILE']=str(wrong)
    cli(repos[0],'xfile--service','identity','show',rc=4)
    env['XFILE_UNLOCK_FILE']=str(unlock)
    second_env=dict(env,XFILE_HOME=str(base/'second-device'))
    other=subprocess.run([git,'xfile--service','identity','init'],capture_output=True,text=True,check=True,env=second_env).stdout.strip()
    endpoints=[]
    for i,r in enumerate(repos):
        ep=home/f'peer{i}.sock';endpoints.append(ep)
        profile=base/f'profile{i}'
        profile.write_text(f'workspace {os.urandom(16).hex()}\nname Device\nroot {r}\nlisten unix:{ep}\npeer Other{i} {other} tcp:127.0.0.1:7319\n')
        profile.chmod(0o644)
        cli(r,'xfile--service','config','import','--file',profile,rc=4)
        profile.chmod(0o600)
        cli(r,'xfile--service','config','import','--file',profile)
    for i,r in enumerate(repos):
        (r/'private').write_text(f'project{i}')
        cli(r,'xfile','add',f'--to=Other{1-i}','--','private',rc=4)
        cli(r,'xfile','add',f'--to=Other{i}','--','private')
    print(json.dumps({'case':'multi-project-profile-protected-identity','status':'pass'}))
    try:
        with socket.socket(socket.AF_UNIX): pass
    except PermissionError as exc:
        print(json.dumps({'case':'unix-listener-restart','status':'skipped','reason':str(exc)}))
        return
    ep=endpoints[0]
    cmd=[git,'-C',str(repos[0]),'xfile--service','run','--role=peer']
    def started():
        proc=subprocess.Popen(cmd,env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        for _ in range(100):
            assert proc.poll() is None,proc.returncode
            try:
                with socket.socket(socket.AF_UNIX) as s: s.connect(str(ep))
                return proc
            except OSError: time.sleep(.03)
        proc.kill();proc.wait()
        raise RuntimeError('unix socket did not start')
    p=started()
    try:
        assert subprocess.run(cmd,env=env,capture_output=True,timeout=4).returncode==5
        with socket.socket(socket.AF_UNIX) as s:s.connect(str(ep))
    finally:p.terminate();p.wait(5)
    p=started();p.terminate();p.wait(5)
    ep.unlink(missing_ok=True)
    sentinel=base/'regular-file';sentinel.write_text('safe')
    ep.symlink_to(sentinel)
    assert subprocess.run(cmd,env=env,capture_output=True,timeout=4).returncode==5
    assert ep.is_symlink() and sentinel.read_text()=='safe'
    print(json.dumps({'case':'multi-project-profile-protected-identity-unix-restart','status':'pass'}))

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='xf-prof-') as d:
        main(str(Path(sys.argv[1]).resolve()),Path(d).resolve())
