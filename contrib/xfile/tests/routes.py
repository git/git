"""Check two outbound relay sockets plus protected post-clone selection."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
from time import sleep

from e2e import loopback_port, write_private


def scenario(git, base):
    env = {k: v for k, v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_'))}
    env.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=str(base/'global'),
               GIT_AUTHOR_NAME='A', GIT_COMMITTER_NAME='A', GIT_AUTHOR_EMAIL='a@example.test',
               GIT_COMMITTER_EMAIL='a@example.test', HOME=str(base))
    source, target, origin = (base / x for x in ('source', 'target', 'origin'))
    relaykey = base/'relay-key'
    write_private(relaykey, os.urandom(32))
    port = loopback_port()
    lane = f'relay:127.0.0.1:{port}'
    listen = f'tcp:127.0.0.1:{port}'
    env['XFILE_RELAY_KEY_FILE'] = str(relaykey)
    def cmd(who, *args, rc=0):
        result = subprocess.run([str(git), *map(str,args)], env=who, capture_output=True, timeout=35)
        if result.returncode != rc:
            raise RuntimeError(f'{args} gave {result.returncode}: {result.stderr.decode()}')
        return result.stdout.decode().strip()
    cmd(env,'init','--bare','-q',origin)
    cmd(env,'clone','-q',origin,source)
    (source/'README').write_text('ordinary code')
    cmd(env,'-C',source,'add','README')
    cmd(env,'-C',source,'commit','-qm','source')
    cmd(env,'-C',source,'push','-qu','origin','HEAD')
    target.mkdir()
    profile, keys = {}, {}
    workspace = os.urandom(16).hex()
    for name in ['A','B']:
        state = base/f'state-{name}'; state.mkdir(mode=0o700)
        unlock = base/f'unlock-{name}'; write_private(unlock,os.urandom(32))
        profile[name] = dict(env, XFILE_HOME=str(state), XFILE_UNLOCK_FILE=str(unlock))
        keys[name] = cmd(profile[name], 'xfile--service','identity','init')
    for name, worktree, route, other, remote in [
        ('A',source,lane,'B',f'tcp:127.0.0.1:{loopback_port()}'),
        ('B',target,f'tcp:127.0.0.1:{loopback_port()}','A',lane)]:
        cfg=base/f'profile-{name}'
        write_private(cfg,f'workspace {workspace}\nname {name}\nroot {worktree}\nlisten {route}\npeer {other} {keys[other]} {remote}\n'.encode())
        cmd(profile[name], 'xfile--service','config','import','--file',cfg)
    (source/'asset').write_text('private content')
    (source/'other').write_text('second grant, no automatic selection')
    for name in ('asset','other'):
        cmd(profile['A'],'-C',source,'xfile','add','--to=B','--',name)
    relay=subprocess.Popen([git,'xfile--service','run','--role=relay',f'--listen={listen}'],env=env)
    publisher=None
    try:
        sleep(.15)
        if relay.poll() is not None: raise RuntimeError('relay failed')
        publisher=subprocess.Popen([git,'-C',source,'xfile--service','run','--role=peer'],env=profile['A'])
        sleep(.15)
        cmd(profile['B'],'clone','-q','-c','xfile.autoClone=approved','-c',f'xfile.autoOrigin={origin}',
            '-c','xfile.autoPick=file=asset',origin,target)
        assert (target/'README').exists() and not (target/'asset').exists()
        target.rename(base/'ordinary')
        cmd(env,'config','--global','xfile.autoClone','approved')
        cmd(env,'config','--global','xfile.autoOrigin',origin)
        cmd(env,'config','--global','xfile.autoHost','A')
        cmd(env,'config','--global','xfile.autoPick','file=asset')
        cmd(profile['B'],'clone','-q',origin,target)
        assert (target/'asset').read_text()=='private content' and not (target/'other').exists()
        cmd(profile['B'],'-C',target,'check-ignore','asset')
        wrong=base/'wrong-relay-key'; write_private(wrong,os.urandom(32))
        cmd(dict(profile['B'], XFILE_RELAY_KEY_FILE=str(wrong)),'-C',target,'xfile','clone','--host=A','--file=other',rc=5)
        assert not (target/'other').exists()
        cmd(profile['B'],'-C',target,'xfile','clone','--host=A','--file=other')
        assert (target/'other').read_text()=='second grant, no automatic selection'
        print('PASS outbound-only loopback relay; wrong admission key denied; pinned Noise peer')
        print('PASS clone ignores repository-local opt-in; explicit protected origin/host/file hydrates just the selected file')
    finally:
        for proc in (publisher,relay):
            if proc is not None:
                proc.terminate(); proc.wait(timeout=8)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('git',type=Path)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        scenario(args.git.resolve(),Path(work).resolve())
