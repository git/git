"""Exercise authenticated discovery, source selection and outbound-only first contact."""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import socket
import subprocess
import sys
import tempfile
import time

from e2e import digest, loopback_port, write_private
from invitations import Terminal
from peer_resume import Link


def scenario(git, base, previous_git=None, outbound_only=False):
    origin = base / 'origin.git'
    bundle = base / 'admission'
    defaults = {k: v for k, v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_'))}
    defaults.update(GIT_CONFIG_NOSYSTEM='1', GIT_TERMINAL_PROMPT='1',
                    GIT_COMMITTER_NAME='Link test', GIT_AUTHOR_NAME='Link test',
                    GIT_AUTHOR_EMAIL='test@example.invalid', GIT_COMMITTER_EMAIL='test@example.invalid',
                    XFILE_UNLOCK_BACKEND='file', XFILE_INVITE_INTERFACE='none')
    accounts = {}
    repos = {}
    for name in ('hub', 'A', 'C', 'D', 'first', 'host', 'picker', 'all', 'direct',
                 'bad', 'other', 'outside', 'conflict', 'wait', 'background', 'reonline', 'revoked',
                 'pickall', 'pickhost'):
        home = base / ('home-' + name)
        home.mkdir(mode=0o700)
        accounts[name] = dict(defaults, HOME=str(home), XDG_CONFIG_HOME=str(home / '.config'),
                              GIT_CONFIG_GLOBAL=str(home / '.gitconfig'))
        repos[name] = base / ('repo-' + name)

    def run(who, *args, expected=0, executable=git):
        result = subprocess.run([executable, *map(str, args)], env=accounts[who],
                                cwd=base, capture_output=True, stdin=subprocess.DEVNULL, timeout=45)
        if expected is not None and result.returncode != expected:
            raise AssertionError((args, expected, result.returncode, result.stderr[-1000:]))
        return result

    def xfile(who, *args, **kw):
        return run(who, '-C', repos[who], 'xfile', *args, **kw)

    def objects():
        return (run('hub', '-C', origin, 'show-ref').stdout,
                run('hub', '-C', origin, 'cat-file', '--batch-all-objects', '--batch-check').stdout)

    def publish(who, directory, content):
        path = repos[who] / directory
        path.mkdir()
        (path / 'part').write_bytes(content)
        executable = previous_git if who == 'A' and previous_git else git
        xfile(who, 'add', '--local-only', '--', directory, executable=executable)

    def verify(who, source, directory):
        part = Path(directory) / 'part'
        assert digest(repos[who] / part) == digest(repos[source] / part), part
        entries = json.loads(xfile(who, 'list', '--json').stdout)
        assert any(e['path'] == directory and e['state'] == 'ready' for e in entries)
        assert not run(who, '-C', repos[who], 'ls-files', '--', directory).stdout
        run(who, '-C', repos[who], 'check-ignore', '--', part)
        assert not (repos[who] / 'private').exists()

    @contextlib.contextmanager
    def service(who, *args):
        log = base / (who + '.log')
        with log.open('ab') as output:
            proc = subprocess.Popen([git, *map(str, args)], env=accounts[who], cwd=base,
                                    stdin=subprocess.DEVNULL, stdout=output, stderr=output)
            try:
                yield proc
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()

    def wait_fetch(who, publisher, process, *options):
        # Registration and process startup are asynchronous; retry only discovery misses.
        deadline = time.monotonic() + 12
        while True:
            if process.poll() is not None:
                raise AssertionError((publisher, process.returncode, (base / (publisher + '.log')).read_text()))
            result = xfile(who, 'clone', *options, expected=None)
            if result.returncode == 0:
                return result
            if result.returncode != 5 or time.monotonic() > deadline:
                raise AssertionError((who, options, result.returncode, result.stderr))
            time.sleep(.12)

    for who in accounts:
        run(who, 'config', '--global', 'xfile.linkBackend', 'coordinator')
    run('hub', 'init', '-q', '--bare', origin)
    run('A', 'clone', '-q', origin, repos['A'])
    (repos['A'] / 'README').write_text('ordinary tracked project\n')
    run('A', '-C', repos['A'], 'add', 'README')
    run('A', '-C', repos['A'], 'commit', '-qm', 'seed')
    run('A', '-C', repos['A'], 'push', '-q', 'origin', 'HEAD')
    before = objects()
    for who in accounts:
        if who not in ('hub', 'A'):
            run(who, 'clone', '-q', origin, repos[who])
    run('other', '-C', repos['other'], 'remote', 'set-url', 'origin', str(origin) + '-unrelated')
    payload_size = 5 * 1024 * 1024 + 17
    publish('A', 'xfdoc', os.urandom(payload_size))
    publish('A', 'private', b'never exposed')
    publish('C', 'docs', b'second publisher')
    publish('C', 'drawings', b'another directory on the same publisher')
    publish('D', 'xfdoc', b'different owner with colliding destination')

    publisher_key = run('A', '-C', repos['A'], 'xfile--service', 'identity', 'show',
                        executable=previous_git or git).stdout
    admin_port = loopback_port()

    def start_hub(stack):
        hub = stack.enter_context(service('hub', 'xfile--service', 'hub', 'run',
                                          f'--listen=tcp:127.0.0.1:{admin_port}'))
        deadline = time.monotonic() + 8
        while True:
            try:
                with socket.create_connection(('127.0.0.1', admin_port), timeout=.3):
                    return hub
            except OSError:
                if hub.poll() is not None or time.monotonic() >= deadline:
                    raise AssertionError(('coordinator startup', (base / 'hub.log').read_text()))
                time.sleep(.05)

    with contextlib.ExitStack() as stack:
        # Counting the bytes that actually cross the coordinator distinguishes
        # an encrypted relay transfer from a direct transfer on one test host.
        proxy = stack.enter_context(contextlib.closing(Link(admin_port)))
        run('hub', 'xfile--service', 'hub', 'init', f'--bundle={bundle}',
            f'--endpoint=tcp:127.0.0.1:{proxy.port}', f'--origin={origin}')
        assert bundle.stat().st_mode & 0o077 == 0
        for who in accounts:
            if who not in ('hub', 'outside', 'bad'):
                if who in ('A', 'first'):
                    # This is administrator staging. Neither endpoint invokes any
                    # enrollment command before its link/clone operation.
                    directory = Path(accounts[who]['XDG_CONFIG_HOME']) / 'git/xfile'
                    directory.mkdir(parents=True, mode=0o700)
                    key = hashlib.sha256(os.fsencode(origin)).hexdigest()
                    path = directory / (key + '.bundle')
                    if who == 'first':
                        altered, substitutions = re.subn(rb'(?m)^origin [a-f0-9]{64}$',
                                                          b'origin ' + b'0' * 64,
                                                          bundle.read_bytes())
                        assert substitutions == 1
                        write_private(path, altered)
                        xfile(who, 'clone', '--all', expected=4)
                        path.unlink()
                    write_private(path, bundle.read_bytes())
                    if who == 'first':
                        path.chmod(0o644)
                        xfile(who, 'clone', '--all', expected=4)
                        path.chmod(0o600)
                else:
                    run(who, 'xfile--service', 'hub', 'enroll', f'--bundle={bundle}')
        bad_bundle = base / 'wrong-admission'
        modified, substitutions = re.subn(rb'(?m)^token [a-f0-9]{64}$',
                                          b'token ' + os.urandom(32).hex().encode(),
                                          bundle.read_bytes())
        assert substitutions == 1
        write_private(bad_bundle, modified)
        run('bad', 'xfile--service', 'hub', 'enroll', f'--bundle={bad_bundle}')
        if outbound_only:
            fixture = Path(__file__).with_name('link_outbound.c')
            library = base / 'link-outbound.so'
            marker = base / 'direct-blocked'
            subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-shared', '-fPIC', '-O2',
                            '-Wall', '-Wextra', '-Werror', str(fixture), '-o', str(library), '-ldl'],
                           check=True)
            accounts['first'].update(LD_PRELOAD=str(library), XFILE_TEST_HUB_PORT=str(proxy.port),
                                     XFILE_TEST_BLOCKED=str(marker))
        else:
            run('first', 'config', '--global', 'xfile.linkDirect', 'false')
        for who in ('host', 'all', 'picker', 'conflict', 'wait'):
            run(who, 'config', '--global', 'xfile.linkDirect', 'false')
        assert run('A', '-C', repos['A'], 'xfile--service', 'identity', 'show').stdout == publisher_key
        hub = start_hub(stack)
        a = stack.enter_context(service('A', '-C', repos['A'], 'xfile', 'link', '--foreground', '--dir=xfdoc', '--name=Alpha'))
        c = stack.enter_context(service('C', '-C', repos['C'], 'xfile', 'link', '--foreground', '--all', '--name=Charlie'))
        start = proxy.rx
        wait_fetch('first', 'A', a, '--host=Alpha', '--dir=xfdoc')
        relay_bytes = proxy.rx - start
        assert relay_bytes >= payload_size, (relay_bytes, payload_size)
        verify('first', 'A', 'xfdoc')
        if outbound_only:
            assert marker.exists(), 'the default client never attempted a direct connection'
            print('PASS direct TCP refusal followed by automatic relay, default receiving client')
        assert not (repos['first'] / 'docs').exists()
        denied = xfile('first', 'clone', '--host=Alpha', '--dir=private', expected=None)
        assert denied.returncode and not (repos['first'] / 'private').exists()
        # A second clone must preserve a user's edit on the receiving device.
        local = repos['first'] / 'xfdoc/part'
        local.write_bytes(b'user edit')
        xfile('first', 'clone', '--host=Alpha', '--dir=xfdoc', expected=None)
        assert local.read_bytes() == b'user edit'

        wait_fetch('host', 'C', c, '--host=Charlie', '--all')
        verify('host', 'C', 'docs')
        verify('host', 'C', 'drawings')
        assert not (repos['host'] / 'xfdoc').exists()
        xfile('all', 'clone', '--all')
        verify('all', 'A', 'xfdoc')
        verify('all', 'C', 'docs')
        verify('all', 'C', 'drawings')
        assert not run('all', '-C', repos['all'], 'status', '--porcelain').stdout

        start = proxy.rx
        xfile('direct', 'clone', '--host=Alpha', '--dir=xfdoc')
        direct_bytes = proxy.rx - start
        assert direct_bytes < payload_size // 2, (direct_bytes, payload_size)
        verify('direct', 'A', 'xfdoc')

        with contextlib.closing(Terminal([git, '-C', repos['picker'], 'xfile', 'clone'], accounts['picker'])) as picker:
            menu = picker.expect(rb"(?s)(.*?)Select source number").group(1)
            assert b'Charlie' in menu
            choice = re.search(rb'(\d+)\s+Alpha\b', menu)
            assert choice, menu
            picker.send(choice.group(1))
            dirs = picker.expect(rb'(?s)(.*?)Select directory number').group(1)
            choice = re.search(rb'(\d+)\s+xfdoc\b', dirs)
            assert choice and b'private' not in dirs, dirs
            picker.send(choice.group(1))
            picker.finish()
        verify('picker', 'A', 'xfdoc')
        for who in ('pickhost', 'pickall'):
            with contextlib.closing(Terminal([git, '-C', repos[who], 'xfile', 'clone'], accounts[who])) as picker:
                menu = picker.expect(rb"(?s)(.*?)Select source number").group(1)
                if who == 'pickhost':
                    choice = re.search(rb'(\d+)\s+Charlie\b', menu)
                    assert choice, menu
                    picker.send(choice.group(1))
                    picker.expect(b'Select directory number')
                picker.send(b'all')
                picker.finish()
            verify(who, 'C', 'docs')
            verify(who, 'C', 'drawings')
        verify('pickall', 'A', 'xfdoc')
        assert not (repos['pickhost'] / 'xfdoc').exists()
        for who in ('outside', 'other', 'bad'):
            failure = xfile(who, 'clone', '--all', expected=None)
            assert failure.returncode and b'xfdoc' not in failure.stdout + failure.stderr
            assert not (repos[who] / 'xfdoc').exists()
        d = stack.enter_context(service('D', '-C', repos['D'], 'xfile', 'link', '--foreground', '--dir=xfdoc', '--name=Delta'))
        wait_fetch('wait', 'D', d, '--host=Delta', '--dir=xfdoc')
        xfile('conflict', 'clone', '--all', expected=8)
        assert all(not (repos['conflict'] / path).exists() for path in ('xfdoc', 'docs', 'drawings'))
        d.terminate()
        d.wait(timeout=6)
        xfile('D', 'link', '--name=Delta', '--dir=xfdoc')
        xfile('D', 'link', '--stop')
        # A new daemon must restore both the saved scope and the published alias.
        xfile('D', 'link')
        try:
            xfile('D', 'link')
            deadline = time.monotonic() + 12
            while True:
                result = xfile('background', 'clone', '--host=Delta', '--dir=xfdoc', expected=None)
                if result.returncode == 0:
                    break
                if result.returncode != 5 or time.monotonic() > deadline:
                    raise AssertionError(('background publisher', result.returncode, result.stderr))
                time.sleep(.12)
            verify('background', 'D', 'xfdoc')
        finally:
            xfile('D', 'link', '--stop')
        hub.terminate()
        hub.wait(timeout=5)
        start_hub(stack)
        wait_fetch('reonline', 'C', c, '--host=Charlie', '--all')
        verify('reonline', 'C', 'docs')
        verify('reonline', 'C', 'drawings')
        # The publisher has re-registered on the restarted coordinator.
        wait_fetch('reonline', 'A', a, '--host=Alpha', '--dir=xfdoc')
        verify('reonline', 'A', 'xfdoc')
        xfile('A', 'del', '--', 'xfdoc')
        for republish in (False, True):
            if republish:
                (repos['A'] / 'xfdoc/part').write_bytes(b'new publication, same path')
                xfile('A', 'add', '--local-only', '--', 'xfdoc')
            assert a.poll() is None
            denied = xfile('revoked', 'clone', '--host=Alpha', '--dir=xfdoc', expected=None)
            assert denied.returncode and not (repos['revoked'] / 'xfdoc').exists()
    assert before == objects()
    if previous_git:
        print('PASS dev.4 standalone publication and device identity preserved across enrollment')
    print(f'PASS staged link/clone without client enrollment commands, private directory scope, first-contact relay ({relay_bytes} hub bytes) '
          f'and direct ({direct_bytes} hub bytes), selected and all hosts, interactive clone, SHA-256, '
          'wrong and missing admission credentials, unrelated origin, preflight collisions, '
          'saved scope, coordinator restart, withdrawn/replaced publication and unchanged Git origin')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git', type=Path)
    parser.add_argument('--previous-git', type=Path, default=os.environ.get('XFILE_TEST_PREVIOUS_GIT'),
                        help='optionally create the publisher identity and sealed directories with dev.4')
    parser.add_argument('--outbound-only', action='store_true',
                        help='Linux: deny the first receiver direct TCP, verify automatic relay fallback')
    args = parser.parse_args()
    if args.outbound_only and not sys.platform.startswith('linux'):
        parser.error('--outbound-only requires Linux and a dynamically linked Git binary')
    with tempfile.TemporaryDirectory(prefix='xfile-link-') as tmp:
        scenario(str(args.git.resolve()), Path(tmp).resolve(),
                 str(args.previous_git.resolve()) if args.previous_git else None, args.outbound_only)
