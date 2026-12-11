"""Exercise enrollment through the real git clone and git xfile clone entry points."""
import contextlib
import errno
import hashlib
import json
import os
from pathlib import Path
import pty
import re
import select
import signal
import subprocess
import sys
import tempfile
import time

from e2e import loopback_port


class Terminal:
    """A controlling PTY, including /dev/tty prompts; never log bearer codes."""
    def __init__(self, command, env):
        self.pid, self.fd = pty.fork()
        if not self.pid:
            os.execve(command[0], list(map(str, command)), env)
        self.buffer = b''

    def read(self, timeout):
        if timeout <= 0 or not select.select([self.fd], [], [], timeout)[0]:
            raise AssertionError('terminal timed out')
        return self._read_ready()

    def _read_ready(self):
        try:
            return os.read(self.fd, 16384)
        except OSError as e:
            if e.errno != errno.EIO:
                raise
            return b''

    def expect(self, pattern, timeout=20):
        deadline = time.monotonic() + timeout
        while True:
            match = re.search(pattern, self.buffer)
            if match:
                self.buffer = self.buffer[match.end():]
                return match
            block = self.read(deadline - time.monotonic())
            if not block:
                # Avoid recording bearer invitations in test output.
                raise AssertionError(('terminal closed before', pattern,
                                      re.sub(rb'[0-9a-f]{32,}', b'[redacted]', self.buffer[-1024:])))
            self.buffer += block

    def send(self, line):
        os.write(self.fd, line + b'\n')

    def _wait(self, timeout):
        deadline = time.monotonic() + timeout
        readable = self.fd >= 0
        while True:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                self.pid = 0
                return status
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f'terminal child {self.pid} did not exit within {timeout}s')
            interval = min(.03, remaining)
            if readable:
                if select.select([self.fd], [], [], interval)[0]:
                    # Drain output while waiting so the child can finish writing.
                    readable = bool(self._read_ready())
            else:
                time.sleep(interval)

    def finish(self, expected=0):
        status = self._wait(25)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == expected, (status, expected)

    def close(self):
        # Hang up the terminal before waiting for its session leader to exit.
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1
        if self.pid:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            self._wait(5)


def test_terminal_output():
    command = [sys.executable, '-c', 'import sys; sys.stdout.buffer.write(b"x" * 1048576); sys.exit(7)']
    with contextlib.closing(Terminal(command, os.environ.copy())) as child:
        child.finish(expected=7)
    print('PASS terminal wait drains pending output and preserves the exit status')


def scenario(git, base):
    defaults = {k: v for k, v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_'))}
    defaults.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
                    GIT_AUTHOR_NAME='Test', GIT_COMMITTER_NAME='Test',
                    GIT_AUTHOR_EMAIL='x@example.test', GIT_COMMITTER_EMAIL='x@example.test',
                    XFILE_UNLOCK_BACKEND='file', XFILE_INVITE_INTERFACE='127.0.0.1')
    accounts = {}
    for name in ('A', 'B', 'C', 'D', 'E', 'F'):
        home = base / ('home-' + name)
        home.mkdir(mode=0o700)
        accounts[name] = dict(defaults, HOME=str(home))

    def cli(name, *args, rc=0):
        result = subprocess.run([git, *map(str, args)], env=accounts[name],
                                stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
        assert result.returncode == rc, (args, result.returncode, result.stderr)
        return result.stdout

    source, origin, other, target = [base / p for p in ('source', 'origin', 'other', 'target')]

    def state(name):
        return Path(accounts[name]['HOME']) / '.local/state/git-xfile'

    def profile(name):
        return list(state(name).glob('profile-*'))

    cli('A', 'init', '-q', '--bare', origin)
    cli('A', 'init', '-q', '--bare', other)
    cli('A', 'clone', '-q', origin, source)
    (source / 'README').write_text('ordinary Git content\n')
    cli('A', '-C', source, 'add', 'README')
    cli('A', '-C', source, 'commit', '-qm', 'initial')
    cli('A', '-C', source, 'push', '-q', 'origin', 'HEAD')
    before = cli('A', '-C', origin, 'cat-file', '--batch-all-objects', '--batch-check')
    for label in ('drawings', 'xfdoc'):
        directory = source / label
        directory.mkdir()
        (directory / 'part.step').write_bytes(os.urandom(5 * 1024 * 1024 + 17))
        cli('A', '-C', source, 'xfile', 'add', '--local-only', '--', label)
    single = source / 'private.txt'
    single.write_text('not a directory')
    cli('A', '-C', source, 'xfile', 'add', '--local-only', '--', single.name)
    ports = set()
    while len(ports) < 4:
        ports.add(loopback_port())
    invite_port, data_port, second_invite, second_data = sorted(ports)
    route = f'--connect=tcp:127.0.0.1:{invite_port}'
    offer_cmd = [git, '-C', source, 'xfile', 'invite', '--name=Publisher',
                 f'--port={invite_port}', f'--data-port={data_port}']

    def term(name, args):
        return contextlib.closing(Terminal(args, accounts[name]))

    def fingerprint(terminal):
        proof = terminal.expect(rb'Verification fingerprint: ([a-f0-9-]+)').group(1)
        assert len(proof.replace(b'-', b'')) >= 24
        terminal.expect(b'Type yes to pair')
        return proof

    second_source = base / 'second-source'
    cli('F', 'clone', '-q', origin, second_source)
    (second_source / 'private').mkdir()
    (second_source / 'private/part').write_bytes(b'only on second machine')
    cli('F', '-C', second_source, 'xfile', 'add', '--', 'private')
    other_cmd = [git, '-C', second_source, 'xfile', 'invite', '--all', '--name=SecondPublisher',
                 f'--port={second_invite}', f'--data-port={second_data}']
    with term('A', offer_cmd + ['--dir=xfdoc']) as owner, term('F', other_cmd) as second:
        second.expect(b'Invitation open for comparison')
        owner.expect(b'Invitation open for comparison')
        # No matching project, protected off and no terminal each leave a plain checkout.
        for label, args in [('other-tree', ['clone', other]), ('off', ['-c', 'xfile.autoClone=off', 'clone', origin])]:
            with term('D', [git, *args, base / label]) as empty:
                empty.finish()
        cli('D', 'clone', origin, base / 'ci')
        assert not state('D').exists()

        with term('B', [git, 'clone', origin, target]) as receiver:
            menu = receiver.expect(rb'(?s)(.*?)Select invitation number').group(1)
            assert b'SecondPublisher' in menu, menu
            choice = re.search(rb'(\d+)  Publisher  tcp:', menu)
            assert choice, menu
            receiver.send(choice.group(1))
            assert fingerprint(owner) == fingerprint(receiver)
            owner.send(b'yes')
            receiver.send(b'yes')
            receiver.expect(b'Directories from Publisher')
            receiver.expect(rb'1  xfdoc')
            receiver.expect(b'Select directory number')
            receiver.send(b'1')
            receiver.expect(rb'\[y/N\]')
            receiver.send(b'y')
            receiver.finish()
        owner.expect(b'Serving authorized content')
        assert (target / 'README').is_file() and not (target / 'drawings').exists()
        assert not (target / single.name).exists() and not (target / 'private').exists()
        received = target / 'xfdoc' / 'part.step'
        assert hashlib.sha256(received.read_bytes()).digest() == hashlib.sha256((source / 'xfdoc/part.step').read_bytes()).digest()
        assert json.loads(cli('B', '-C', target, 'xfile', 'list', '--json'))[0]['state'] == 'ready'
        assert not cli('B', '-C', target, 'ls-files', '--', 'xfdoc')
        cli('B', '-C', target, 'check-ignore', 'xfdoc/part.step')

        # A traditional paired source need not publish Git-origin offers.
        # A TTY directory selection must still reach that existing source.
        assert not cli('B', '-C', target, 'ls-remote', 'origin', 'refs/xfile/v6/offers/*')
        received.unlink()
        received.parent.rmdir()
        with term('B', [git, '-C', target, 'xfile', 'clone', '--dir=xfdoc']) as receiver:
            receiver.finish()
        assert received.read_bytes() == (source / 'xfdoc/part.step').read_bytes()
        assert not cli('B', '-C', target, 'ls-files', '--', 'xfdoc')
        print('PASS paired TTY clone --dir with no Git-origin offers: restored file and Git isolation')
    print('PASS ordinary git clone: two concurrent invitations, source selection, mutual verification, scoped grant, SHA-256 and Git isolation')

    third, fourth = base / 'third', base / 'fourth'
    cli('C', 'clone', '-q', origin, third)
    cli('E', 'clone', '-q', other, fourth)
    with term('A', offer_cmd + ['--all', '--code']) as owner:
        code = owner.expect(rb'Invitation code: ([a-f0-9]{32})').group(1)
        # Same invitation endpoint, different origin. No grant or profile on failure.
        for name, checkout, key in [('E', fourth, code), ('C', third, b'0' * 32)]:
            with term(name, [git, '-C', checkout, 'xfile', 'clone', route, '--code']) as wrong:
                wrong.expect(b'Enter to cancel')
                wrong.send(key)
                wrong.finish(expected=6)
            assert not profile(name)
        with term('C', [git, '-C', third, 'xfile', 'clone', route, '--code']) as receiver:
            receiver.expect(b'Enter to cancel')
            receiver.send(code)
            receiver.expect(b'Select directory number')
            receiver.send(b'all')
            receiver.expect(rb'\[y/N\]')
            receiver.send(b'yes')
            receiver.finish()
        owner.expect(b'Serving authorized content')
        # A consumed invitation port is closed while the authorized data service remains up.
        with term('E', [git, '-C', fourth, 'xfile', 'clone', route, '--code']) as replay:
            replay.expect(b'Enter to cancel')
            replay.send(code)
            replay.finish(expected=5)
        for label in ('drawings', 'xfdoc'):
            assert (third / label / 'part.step').read_bytes() == (source / label / 'part.step').read_bytes()
        assert not (third / single.name).exists()
        assert [item['path'] for item in json.loads(cli('B', '-C', target, 'xfile', 'list', '--available', '--json'))] == ['xfdoc']
    print('PASS direct TCP invitation: wrong origin/code, one use, all directories, first recipient grant retained')

    reject = base / 'reject'
    cli('D', 'clone', '-q', origin, reject)
    with term('A', offer_cmd + ['--all']) as owner:
        owner.expect(b'Invitation open for comparison')
        with term('D', [git, '-C', reject, 'xfile', 'clone', route, '--name=Declined']) as receiver:
            assert fingerprint(owner) == fingerprint(receiver)
            owner.send(b'')
            receiver.send(b'yes')
            receiver.finish(expected=5)
        assert not profile('D') and not (reject / 'xfdoc').exists()
        assert 'Declined' not in profile('A')[0].read_text()
    # Retrying an unused invitation must create an independent verification
    # string and must not grant while either side refuses or switches origin.
    join = [git, '-C', reject, 'xfile', 'clone', route, '--name=Declined']
    with term('A', offer_cmd + ['--all']) as owner:
        owner.expect(b'Invitation open for comparison')
        with term('D', join + ['--code']) as wrong_mode:
            wrong_mode.expect(b'Enter to cancel')
            wrong_mode.send(b'0' * 32)
            wrong_mode.finish(expected=6)
        old = None
        for change_origin in (False, True):
            with term('D', join) as receiver:
                proof = fingerprint(owner)
                assert proof == fingerprint(receiver) and proof != old
                old = proof
                if change_origin:
                    cli('D', '-C', reject, 'remote', 'set-url', 'origin', other)
                owner.send(b'yes')
                receiver.send(b'yes' if change_origin else b'')
                receiver.finish(expected=4 if change_origin else 5)
                if change_origin:
                    cli('D', '-C', reject, 'remote', 'set-url', 'origin', origin)
            assert not profile('D') and not (reject / 'xfdoc').exists()
            assert 'Declined' not in profile('A')[0].read_text()
    print('PASS recipient refusal, mismatched modes, fresh session fingerprints and pre-grant origin recheck')
    assert cli('A', '-C', origin, 'cat-file', '--batch-all-objects', '--batch-check') == before
    print('PASS publisher refusal leaves no recipient grant, peer pin or materialized data')

    # Docker Desktop can publish TCP on localhost without routing multicast.
    # Use a dynamic forwarded port so concurrent test runs stay independent.
    for name in ('D', 'E'):
        accounts[name].update(XFILE_INVITE_INTERFACE='none',
                              XFILE_INVITE_LOCAL_PORT=str(invite_port))
    with term('A', offer_cmd + ['--interface=none', '--dir=xfdoc']) as owner:
        owner.expect(b'Invitation open for comparison')
        with term('E', [git, '-C', fourth, 'xfile', 'clone']) as unrelated:
            unrelated.finish(expected=5)
        assert not profile('E')
        with term('D', [git, 'clone', origin, base / 'tcp-only']) as receiver:
            receiver.expect(rb'Publisher  tcp:127\.0\.0\.1:' + str(invite_port).encode())
            receiver.expect(b'Select invitation number')
            receiver.send(b'1')
            assert fingerprint(owner) == fingerprint(receiver)
            owner.send(b'yes')
            receiver.send(b'yes')
            receiver.expect(b'Select directory number')
            receiver.send(b'1')
            receiver.expect(rb'\[y/N\]')
            receiver.send(b'yes')
            receiver.finish()
        received = base / 'tcp-only/xfdoc/part.step'
        assert received.read_bytes() == (source / 'xfdoc/part.step').read_bytes()
    print('PASS plain clone with multicast disabled: localhost mapped-port discovery, wrong origin filtered, verified content')


if __name__ == '__main__':
    test_terminal_output()
    with tempfile.TemporaryDirectory(prefix='xf-invitations-') as tmp:
        scenario(str(Path(sys.argv[1]).resolve()), Path(tmp).resolve())
