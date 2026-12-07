"""Exercise terminal selection against two running, independently keyed publishers."""
import errno
import hashlib
import os
from pathlib import Path
import pty
import select
import socket
import subprocess
import sys
import tempfile
import time

from e2e import loopback_port, write_private


def dialog(command, env, replies, rc=0):
    master, slave = pty.openpty()
    child = None
    output = bytearray()
    try:
        child = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave, env=env)
        os.close(slave)
        slave = -1
        deadline = time.monotonic() + 40
        index = 0
        seen = 0
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([master], [], [], remaining)[0]:
                raise AssertionError(('timeout', command, output.decode(errors='replace')))
            try:
                part = os.read(master, 8192)
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
                part = b''
            if not part:
                break
            output.extend(part)
            if index < len(replies):
                marker, answer = replies[index]
                position = output.find(marker.encode(), seen)
                if position >= 0:
                    seen = position + len(marker)
                    index += 1
                    os.write(master, (answer + '\n').encode())
        assert child.wait(timeout=5) == rc and index == len(replies), bytes(output)
        return bytes(output)
    finally:
        if child is not None and child.poll() is None:
            child.kill()
            child.wait()
        if slave != -1:
            os.close(slave)
        os.close(master)


def test(git, base):
    env = {k: v for k, v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_'))}
    env.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
               GIT_TERMINAL_PROMPT='1', XFILE_UNLOCK_BACKEND='file')
    repos, keys, profiles, ports = {}, {}, {}, {}
    workspace = os.urandom(16).hex()

    def cli(profile, *args):
        result = subprocess.run([git, *map(str, args)], env=profile, stdin=subprocess.DEVNULL,
                                capture_output=True, timeout=30)
        assert result.returncode == 0, (args, result.stderr)
        return result.stdout.decode().strip()

    origin = str(base / 'origin')
    cli(env, 'init', '--bare', '-q', origin)
    seed = base / 'seed'
    cli(env, 'clone', '-q', origin, seed)
    (seed / 'README').write_text('tracked source')
    cli(env, '-C', seed, 'add', 'README')
    cli(env, '-C', seed, '-c', 'user.name=Test', '-c', 'user.email=test@example.invalid',
        'commit', '-qm', 'seed')
    cli(env, '-C', seed, 'push', '-q', 'origin', 'HEAD')
    for name in 'ABC':
        repos[name] = base / name
        home = base / ('account-' + name)
        home.mkdir(mode=0o700)
        profiles[name] = dict(env, HOME=str(home))
        ports[name] = loopback_port()
        cli(profiles[name], 'clone', '-q', origin, repos[name])
        keys[name] = cli(profiles[name], '-C', repos[name], 'xfile--service', 'identity', 'show')
    for name in 'ABC':
        peers = 'AC' if name == 'B' else 'B'
        entries = [f'workspace {workspace}', f'name {name}', f'root {repos[name]}',
                   f'listen tcp:127.0.0.1:{ports[name]}']
        entries.extend(f'peer {peer} {keys[peer]} tcp:127.0.0.1:{ports[peer]}' for peer in peers)
        manifest = base / ('profile-' + name)
        write_private(manifest, ('\n'.join(entries) + '\n').encode())
        cli(profiles[name], '-C', repos[name], 'xfile--service', 'config', 'import', '--file', manifest)

    def publish(owner, dirname, contents, scope='--to=B'):
        path = repos[owner] / dirname
        path.mkdir()
        (path / 'part').write_bytes(contents)
        cli(profiles[owner], '-C', repos[owner], 'xfile', 'add', scope, '--', dirname)

    data = os.urandom(128 * 1024)
    publish('A', 'shared', b'A')
    publish('C', 'shared', data)
    publish('C', 'private', b'only for C', '--local-only')
    publish('C', 'z-asset', b'second')
    (repos['C'] / 'standalone').write_bytes(b'not a directory')
    cli(profiles['C'], '-C', repos['C'], 'xfile', 'add', '--to=B', '--', 'standalone')

    servers = []
    try:
        for name in 'AC':
            process = subprocess.Popen([git, '-C', str(repos[name]), 'xfile--service', 'run',
                                        '--role=peer'], env=profiles[name], stdin=subprocess.DEVNULL)
            servers.append(process)
            for _ in range(100):
                assert process.poll() is None
                try:
                    with socket.create_connection(('127.0.0.1', ports[name]), timeout=.1):
                        break
                except OSError:
                    time.sleep(.02)
            else:
                raise AssertionError(f'{name} did not listen')

        command = [git, '-C', str(repos['B']), 'xfile', 'clone']
        host_prompt = 'Select source number'
        dir_prompt = 'Select directory number'
        confirm = '[y/N]'
        out = dialog(command + ['--dir=shared'], dict(profiles['B'], GIT_TERMINAL_PROMPT='0'),
                     [], rc=8)
        assert b'Select source' not in out
        dialog(command, profiles['B'], [(host_prompt, '')])
        dialog(command, profiles['B'], [(host_prompt, '1'), (dir_prompt, '')])
        dialog(command, profiles['B'], [(host_prompt, '2'), (dir_prompt, 'all'), (confirm, 'n')])
        assert not (repos['B'] / 'shared').exists()
        dialog(command + ['--interactive'], profiles['B'], [(host_prompt, '2'), (dir_prompt, '1'), (confirm, 'y')])
        assert hashlib.sha256((repos['B'] / 'shared' / 'part').read_bytes()).digest() == hashlib.sha256(data).digest()
        assert not (repos['B'] / 'z-asset').exists()
        (repos['B'] / 'z-asset').mkdir()
        conflict = repos['B'] / 'z-asset' / 'part'
        conflict.write_bytes(b'local')
        specific = command + ['--interactive', '--host=C']
        dialog(specific, profiles['B'], [(dir_prompt, 'all'), (confirm, 'y')], rc=3)
        assert conflict.read_bytes() == b'local'
        conflict.unlink()
        conflict.parent.rmdir()
        dialog(specific, profiles['B'], [(dir_prompt, 'all'), (confirm, 'yes')])
        assert conflict.read_bytes() == b'second'
        for name in ('standalone', 'private'):
            assert not (repos['B'] / name).exists()
        assert not cli(profiles['B'], '-C', repos['B'], 'ls-files', '--', 'shared', 'z-asset')
        assert cli(profiles['B'], '-C', repos['B'], 'check-ignore', 'shared/', 'z-asset/') == 'shared/\nz-asset/'
        print('PASS source and directory menus, cancel at three stages, one/all, conflict, integrity and ACL')

        # Pre-pair new worktree paths to exercise ordinary git clone on a
        # terminal without reissuing the invitation. Change origin through a
        # different remote name for the second case: the CLI origin must win.
        base_profile = (base / 'profile-B').read_text()
        for label in ('paired', 'mismatch'):
            target = base / ('clone-' + label)
            target.mkdir()
            cfg = base / ('cfg-' + label)
            write_private(cfg, base_profile.replace(f'root {repos["B"]}\n',
                                                    f'root {target}\n').encode())
            cli(profiles['B'], '-C', repos['B'], 'xfile--service', 'config', 'import', '--file', cfg)
            target.rmdir()
            if label == 'paired':
                dialog([git, 'clone', origin, str(target)], profiles['B'],
                       [(host_prompt, '2'), (dir_prompt, '1'), (confirm, 'y')])
                assert (target / 'shared' / 'part').read_bytes() == data
            else:
                out = dialog([git, 'clone', '-o', 'upstream', '-c', 'remote.origin.url=other',
                              origin, str(target)], profiles['B'], [])
                assert not (target / 'shared').exists() and b'Select' not in out
            assert (target / 'README').read_text() == 'tracked source'
        print('PASS real git clone post-checkout selection and exact-origin mismatch')

        # A protected "off" suppresses prompting even with a terminal.
        for label, opts, variables in (
                ('off', ['-c', 'xfile.autoClone=off', 'clone'], {}),
                ('quiet', ['clone', '-q'], {}),
                ('noprompt', ['clone'], {'GIT_TERMINAL_PROMPT': '0'})):
            clone_env = dict(profiles['B'], **variables)
            target = base / ('new-' + label)
            out = dialog([git, *opts, origin, str(target)], clone_env, [])
            assert (target / '.git').is_dir() and b'Select' not in out
        print('PASS quiet, disabled prompts and protected autoClone=off')
    finally:
        for server in servers:
            server.terminate()
        for server in servers:
            server.wait(timeout=5)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='xf-pick-') as directory:
        test(str(Path(sys.argv[1]).resolve()), Path(directory).resolve())
