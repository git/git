"""Exercise a Git-origin grant for exactly one file and one device."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from e2e import digest
from invitations import Terminal


def scenario(git, base, previous=None):
    origin = base / 'project.git'
    repos = {who: base / ('checkout-' + who) for who in ('A', 'B', 'C')}
    envs = {}
    for who in repos:
        home = base / ('home-' + who)
        home.mkdir(mode=0o700)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(('GIT_', 'XFILE_', 'XDG_'))}
        env.update(HOME=str(home), GIT_CONFIG_NOSYSTEM='1', LC_ALL='C')
        if sys.platform == 'darwin':
            env['XFILE_UNLOCK_BACKEND'] = 'file'  # Do not use a test operator's Keychain.
        envs[who] = env

    def run(who, *args, cwd=None, expected=0, binary=git):
        res = subprocess.run([binary, '-C', str(cwd or repos[who]), *map(str, args)],
                             env=envs[who], stdin=subprocess.DEVNULL,
                             capture_output=True, timeout=75)
        if res.returncode != expected:
            raise AssertionError((args, res.returncode, res.stderr[-600:]))
        return res

    run('A', 'init', '--quiet', '--bare', '--template=', origin, cwd=base)
    for who in repos:
        run(who, 'clone', '--quiet', '--template=', origin, repos[who], cwd=base)
        run(who, 'config', '--global', 'xfile.stun', 'off')
    keys = {who: run(who, 'xfile', 'id').stdout.decode().strip() for who in repos}
    assert len(set(keys.values())) == 3

    file = Path('engineering/secret prototype.step')
    other = file.with_name('unselected.step')
    src = repos['A'] / file
    src.parent.mkdir()
    src.write_bytes(os.urandom(4 * 1024 * 1024 + 31))
    (repos['A'] / other).write_bytes(b'private sibling')
    for path in (file, other):
        run('A', 'xfile', 'add', '--local-only', '--', path)
    link = ('xfile', 'link', '--file=' + str(file))
    recipient = '--to=' + keys['B']
    run('A', *link, expected=2)  # A file always requires one recipient.
    for target, code, reason in (
        ('', 2, b'invalid argument'),
        ('unknown-host', 4, b'unknown recipient'),
        ('g' * 64, 4, b'unknown recipient'),
        (keys['A'], 4, b'different device'),
        ('00' * 32, 4, b'different device'),
        ('01' + '00' * 31, 4, b'different device'),
    ):
        result = run('A', *link, '--to=' + target, expected=code)
        assert reason in result.stderr, result.stderr
    assert not run('A', 'for-each-ref', 'refs/xfile/', cwd=origin).stdout
    run('A', 'config', '--global', 'xfile.allowedDevice', keys['C'])
    run('A', *link, recipient, expected=4)
    run('A', 'config', '--global', '--unset', 'xfile.allowedDevice')
    run('A', *link, recipient)
    try:
        if previous:
            old = run('B', 'xfile', 'clone', '--all', expected=5, binary=previous)
            assert os.fsencode(file) not in old.stdout + old.stderr
            assert not (repos['B'] / file).exists()
            print('PASS dev.6 receiver declines dev.7 file catalog without materializing data')
        denied = run('C', 'xfile', 'clone', '--all', expected=5)
        assert b'explicitly denied' in denied.stderr
        assert os.fsencode(file) not in denied.stdout + denied.stderr
        assert not (repos['C'] / file).exists()
        # Wrong kind, sibling, and parent-directory expansion are disallowed.
        run('B', 'xfile', 'clone', '--dir=' + str(file), expected=5)
        run('B', 'xfile', 'clone', '--file=' + str(other), expected=5)
        run('B', 'xfile', 'clone', '--dir=' + str(file.parent), expected=5)
        assert not (repos['B'] / file).exists() and not (repos['B'] / other).exists()
        run('B', 'xfile', 'clone', '--file=' + str(file))
        assert digest(repos['B'] / file) == digest(src)
        assert not run('B', 'ls-files', '--', file).stdout
        run('B', 'check-ignore', '--quiet', '--', file)
        rows = json.loads(run('B', 'xfile', 'list', '--json').stdout)
        assert len(rows) == 1 and rows[0]['path'] == str(file) and rows[0]['state'] == 'ready'
        menu = Terminal([git, '-C', str(repos['B']), 'xfile', 'clone'], envs['B'])
        try:
            choices = menu.expect(rb'(?s)(.*?)Select file number').group(1)
            assert os.fsencode(file) in choices and os.fsencode(other) not in choices
            menu.send(b'1')
            menu.finish()
        finally:
            menu.close()
        oid = run('A', 'hash-object', '--', file).stdout.decode().strip()
        assert subprocess.run([git, '-C', str(origin), 'cat-file', '-e', oid],
                              env=envs['A'], capture_output=True).returncode != 0
        assert not run('A', 'for-each-ref', '--format=%(refname)', 'refs/heads',
                       'refs/tags', cwd=origin).stdout
        run('A', 'xfile', 'del', '--', file)
        fresh = base / 'fresh-B'
        run('B', 'clone', '--quiet', '--template=', origin, fresh, cwd=base)
        run('B', 'xfile', 'clone', '--file=' + str(file), cwd=fresh, expected=5)
        assert not (fresh / file).exists() and digest(repos['B'] / file) == digest(src)
    finally:
        run('A', 'xfile', 'link', '--stop')
    # A learned this alias in its trusted local pairing profile. A different
    # device writing arbitrary origin refs cannot choose the key behind it.
    profile = base / 'known-devices'
    with os.fdopen(os.open(profile, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), 'w') as out:
        out.write('workspace ' + os.urandom(16).hex() + '\nname Publisher\nroot ' + str(repos['A']) +
                  '\nlisten tcp:127.0.0.1:39001\npeer Laptop ' + keys['B'] + ' tcp:127.0.0.1:39002\n')
    run('A', 'xfile--service', 'config', 'import', '--file', profile)
    run('A', 'xfile', 'add', '--local-only', '--', file)
    run('A', *link, '--to=Laptop')
    try:
        run('B', 'xfile', 'clone', '--all', cwd=fresh)
        assert digest(fresh / file) == digest(src) and not (fresh / other).exists()
    finally:
        run('A', 'xfile', 'link', '--stop')
    print('PASS Git-origin directed file, three independent devices, recipient and kind checks, '
          'no sibling disclosure, SHA-256, ignore protection, withdrawal and retained receiver copy')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as work:
        scenario(str(Path(sys.argv[1]).resolve()), Path(work).resolve(),
                 str(Path(sys.argv[2]).resolve()) if len(sys.argv) > 2 else None)
