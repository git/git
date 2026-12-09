"""Exercise two-command Git-origin discovery with ordinary working clones."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import stat
import subprocess
import sys
import tempfile

from invitations import Terminal


def origin_dns(git, base):
    """Exercise SSH/curl diagnostic shapes without using DNS or a network."""
    home = base / 'home'
    origin = base / 'empty.git'
    repo = base / 'checkout'
    home.mkdir(mode=0o700)
    env = {k: v for k, v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_'))}
    env.update(HOME=str(home), XDG_CONFIG_HOME=str(home / '.config'), GIT_CONFIG_NOSYSTEM='1',
               GIT_CONFIG_GLOBAL=str(home / '.gitconfig'), XFILE_UNLOCK_BACKEND='file',
               GIT_SSH_VARIANT='ssh', XFILE_INVITE_INTERFACE='none',
               XF_TEST_GIT=git, XF_TEST_ORIGIN=str(origin))

    def run(*args, expected=0):
        result = subprocess.run([git, *map(str, args)], cwd=base, env=env, timeout=40,
                                stdin=subprocess.DEVNULL, capture_output=True)
        assert result.returncode == expected, (args, result.stderr)
        return result.stdout + result.stderr

    run('init', '-q', '--bare', origin)
    run('clone', '-q', origin, repo)
    run('-C', repo, 'remote', 'set-url', 'origin', 'ssh://canary.invalid/project')
    run('config', '--global', 'xfile.stun', 'off')
    helper = base / 'fake-ssh'
    counter = base / 'attempts'
    helper.write_text("""#!/bin/sh
case "$XF_TEST_CASE:$*" in
    push:*git-upload-pack*|empty:*git-upload-pack*)
        printf r >> "$XF_TEST_COUNT"
        exec "$XF_TEST_GIT" upload-pack "$XF_TEST_ORIGIN"
        ;;
    push:*git-receive-pack*) printf w >> "$XF_TEST_COUNT" ;;
    *) printf x >> "$XF_TEST_COUNT" ;;
esac
if test "$XF_TEST_CASE" = transient && test "$(wc -c < "$XF_TEST_COUNT")" -gt 1
then
    exec "$XF_TEST_GIT" upload-pack "$XF_TEST_ORIGIN"
fi
printf '%s\\n' "$XF_TEST_MESSAGE" >&2
# Exercise bounded draining of stderr larger than a pipe buffer.
dd if=/dev/zero bs=1024 count=160 1>&2 2>/dev/null
exit 255
""")
    helper.chmod(0o700)
    env.update(GIT_SSH_COMMAND=shlex.quote(str(helper)), XF_TEST_COUNT=str(counter))
    hint = b'DNS lookup failure'
    ssh = 'ssh: Could not resolve hostname canary.invalid: Temporary failure in name resolution'
    cases = [
        ('ssh', ssh, 2),
        ('proxy', "fatal: unable to access 'https://canary.invalid/': Could not resolve proxy: canary.invalid", 2),
        ('auth', 'canary.invalid: Permission denied (publickey).', 1),
        ('remote', 'remote: ' + ssh, 1),
        ('transient', ssh, 2),
    ]
    for label, message, attempts in cases:
        counter.write_bytes(b'')
        env.update(XF_TEST_CASE=label, XF_TEST_MESSAGE=message)
        output = run('-C', repo, 'xfile', 'clone', '--all', expected=5)
        assert counter.read_bytes() == b'x' * attempts, (label, output)
        assert output.count(hint) == (1 if label in ('ssh', 'proxy') else 0), (label, output)
        assert b'canary.invalid' not in output, (label, output)
        if label == 'transient':
            # The repeated query successfully listed the intentionally empty origin.
            assert b'run git xfile link' in output, output

    def failed_probe(label, message, expected, diagnostic, attempts):
        """The normal command must retain the origin failure, including in a TTY."""
        for interactive in (True, False):
            counter.write_bytes(b'')
            env.update(XF_TEST_CASE=label, XF_TEST_MESSAGE=message)
            if interactive:
                with contextlib.closing(Terminal([git, '-C', repo, 'xfile', 'clone'], env)) as terminal:
                    output = terminal.expect(rb'(?s).*?xfile: [^\r\n]*\(exit [0-9]+\)',
                                             timeout=40).group(0)
                    terminal.finish(expected=expected)
            else:
                output = run('-C', repo, 'xfile', 'clone', expected=expected)
            assert diagnostic in output, (label, interactive, output)
            assert b'No matching XFile invitation' not in output, (label, interactive, output)
            assert b'canary.invalid' not in output and b'secret-canary-token' not in output
            assert counter.read_bytes() == attempts, (label, interactive, output)
            assert not list(home.rglob('identity')), (label, interactive)

    failed_probe('auth', 'canary.invalid: Permission denied (publickey).\n'
                 'https://user:secret-canary-token@canary.invalid/project',
                 5, b'cannot read XFile publisher records from origin', b'x')
    failed_probe('empty', '', 5, b'origin has no XFile publisher records', b'r')
    run('-C', repo, 'config', 'remote.origin.pushurl', 'ssh://canary.invalid/other')
    try:
        failed_probe('preflight', '', 4, b'Git origin preflight', b'')
    finally:
        run('-C', repo, 'config', '--unset', 'remote.origin.pushurl')
    print('PASS bare clone retains origin authentication, empty-list and preflight diagnostics in TTY and noninteractive use')

    directory = repo / 'xfdoc'
    directory.mkdir()
    (directory / 'part.step').write_text('fixture')
    run('-C', repo, 'xfile', 'add', '--', 'xfdoc')
    counter.write_bytes(b'')
    env.update(XF_TEST_CASE='push', XF_TEST_MESSAGE=ssh)
    output = run('-C', repo, 'xfile', 'link', '--all', expected=5)
    assert counter.read_bytes() == b'rw', output
    assert output.count(hint) == 1 and b'canary.invalid' not in output, output
    assert not run('--git-dir', origin, 'for-each-ref', 'refs/xfile')
    print('PASS bounded SSH/proxy DNS diagnostics, one read retry, no push retry, authorization errors distinct')


def scenario(git, base):
    origin = base / 'origin.git'
    envs = {}
    repos = {}
    for who in ('A', 'B', 'C', 'D', 'reverse', 'readonly', 'legacy'):
        home = base / ('home-' + who)
        home.mkdir(mode=0o700)
        env = {k: v for k, v in os.environ.items() if not k.startswith(('XFILE_', 'GIT_'))}
        env.update(HOME=str(home), XDG_CONFIG_HOME=str(home / '.config'),
                   GIT_CONFIG_GLOBAL=str(home / '.gitconfig'), GIT_CONFIG_NOSYSTEM='1',
                   GIT_AUTHOR_NAME='Test', GIT_COMMITTER_NAME='Test', GIT_AUTHOR_EMAIL='a@example.invalid',
                   GIT_COMMITTER_EMAIL='a@example.invalid', XFILE_UNLOCK_BACKEND='file')
        envs[who] = env
        repos[who] = base / ('repo-' + who)

    # Leave a shared parent as we found it. On Darwin this isolated test
    # retains the file backend so it cannot create real login Keychain items.
    receiver_home = Path(envs['B']['HOME'])
    primary_parent = receiver_home / '.local/state'
    primary_parent.mkdir(parents=True)
    primary_parent.chmod(0o775)
    if sys.platform != 'darwin':
        del envs['B']['XFILE_UNLOCK_BACKEND']

    def run(who, *args, expected=0):
        result = subprocess.run([git, *map(str, args)], env=envs[who], cwd=base,
                                stdin=subprocess.DEVNULL, capture_output=True, timeout=100)
        if expected is not None and result.returncode != expected:
            raise AssertionError((who, args, result.returncode, result.stderr[-1200:]))
        return result

    def xf(who, *args, **kw):
        return run(who, '-C', repos[who], 'xfile', *args, **kw)

    def remote(*args):
        return run('A', '--git-dir', origin, *args).stdout

    def term(who, subcommand):
        return contextlib.closing(Terminal([git, '-C', repos[who], 'xfile', subcommand], envs[who]))

    def publish(who, dirname, payload):
        d = repos[who] / dirname
        d.mkdir()
        (d / 'cad.step').write_bytes(payload)
        xf(who, 'add', '--', dirname)

    def verify(who, dirname, content):
        path = Path(dirname) / 'cad.step'
        assert hashlib.sha256((repos[who] / path).read_bytes()).digest() == hashlib.sha256(content).digest()
        assert not run(who, '-C', repos[who], 'ls-files', '--', path).stdout
        run(who, '-C', repos[who], 'check-ignore', '--', path)

    run('A', 'init', '--bare', '-q', origin)
    for who in repos:
        run(who, 'config', '--global', 'xfile.stun', 'off')
        run(who, 'clone', '-q', origin, repos[who])
        if who == 'A':
            (repos[who] / 'README').write_text('project code\n')
            run(who, '-C', repos[who], 'add', 'README')
            run(who, '-C', repos[who], 'commit', '-qm', 'seed')
            run(who, '-C', repos[who], 'push', '-q', 'origin', 'HEAD')
    before = remote('for-each-ref', '--format=%(refname) %(objectname)', 'refs/heads', 'refs/tags')
    data = os.urandom(5 * 1024 * 1024 + 17)
    publish('A', 'xfdoc-secret', data)
    publish('A', 'private', b'not selected for sharing')
    publish('C', 'parts-secret', b'another publisher')
    with contextlib.ExitStack() as stack:
        # Explicitly select only xfdoc-secret; the other ordinary registration
        # must stay outside this saved scope.
        xf('A', 'link', '--dir=xfdoc-secret')
        stack.callback(xf, 'A', 'link', '--stop')
        refs = remote('for-each-ref', '--format=%(objectname)', 'refs/xfile/v6/offers').splitlines()
        assert len(refs) == 1
        advert = remote('cat-file', 'blob', refs[0].decode())
        assert b'xfdoc-secret' not in advert and b'private' not in advert
        xf('C', 'link', '--all', '--name=Second')
        stack.callback(xf, 'C', 'link', '--stop')
        with term('B', 'clone') as t:
            menu = t.expect(rb'(?s)(.*?)Select source number', timeout=70).group(1)
            assert b'Second' in menu and b' via ' not in menu
            # The unselected publisher disappears while the user is looking
            # at the encrypted directory catalog. A should still transfer.
            xf('C', 'link', '--stop')
            row = next(line for line in menu.splitlines()
                       if re.match(rb'\d+\s+', line) and b'Second' not in line)
            t.send(row.split()[0])
            dirs = t.expect(rb'(?s)(.*?)Select directory number').group(1)
            assert b'private' not in dirs and b'xfdoc-secret' in dirs
            t.send(b'1')
            t.finish()
        items = json.loads(xf('B', 'list', '--json').stdout)
        assert any(i['path'] == 'xfdoc-secret' and i['state'] == 'ready' for i in items)
        assert stat.S_IMODE(primary_parent.stat().st_mode) == 0o775
        fallback = receiver_home / '.git-xfile-state'
        assert stat.S_IMODE(fallback.stat().st_mode) == 0o700
        receiver_key = run('B', '-C', repos['B'], 'xfile--service', 'identity', 'show').stdout
        assert re.fullmatch(rb'[0-9a-f]{64}\n', receiver_key)
        # Repairing the original location between processes must not create a
        # second device. Check in a fresh working tree with no XFile marker.
        primary_parent.chmod(0o755)
        fresh = base / 'repo-B-again'
        run('B', 'clone', '-q', origin, fresh)
        assert run('B', '-C', fresh, 'xfile--service', 'identity', 'show').stdout == receiver_key
        assert not (primary_parent / 'git-xfile').exists()
        assert json.loads(xf('B', 'list', '--json').stdout) == items
        print('PASS automatic state fallback: host and directory selection, SHA-256, ready status, stable device after parent repair')
        verify('B', 'xfdoc-secret', data)
        assert not (repos['B'] / 'parts-secret').exists()

        # An upgraded checkout can retain a verified older pairing even when
        # the publisher now serves this project exclusively through Git.
        publisher = run('A', '-C', repos['A'], 'xfile--service', 'identity', 'show').stdout.decode().strip()
        old_repo = repos['legacy']
        profile = base / 'legacy.profile'
        profile.write_text(f'workspace {os.urandom(16).hex()}\nname Legacy\nroot {old_repo}\n'
                           f'listen tcp:127.0.0.1:47362\npeer OldSource {publisher} tcp:127.0.0.1:47362\n')
        profile.chmod(0o600)
        run('legacy', '-C', old_repo, 'xfile--service', 'config', 'import', '--file', profile)
        (old_repo / 'legacy-note').write_text('previously shared\n')
        xf('legacy', 'add', '--to=OldSource', '--', 'legacy-note')
        binding = old_repo / '.git' / 'xfile-binding'
        previous_binding = binding.read_bytes()
        assert not (old_repo / '.git' / 'xfile-git-binding').exists()
        with term('legacy', 'clone') as t:
            dirs = t.expect(rb'(?s)(.*?)Select directory number', timeout=70).group(1)
            assert b'xfdoc-secret' in dirs and b'private' not in dirs
            t.send(b'all')
            t.finish()
        verify('legacy', 'xfdoc-secret', data)
        assert binding.read_bytes() == previous_binding
        print('PASS bare interactive clone discovers Git offers in a legacy-bound checkout')

        xf('C', 'link')
        # A dev.5 coordinator enrollment that was never bound to this checkout
        # must not prevent independent Git discovery. Explicit use of the
        # coordinator still requires the original, valid enrollment.
        bundle_dir = Path(envs['D']['XDG_CONFIG_HOME']) / 'git' / 'xfile'
        bundle_dir.mkdir(mode=0o700, parents=True)
        project_id = hashlib.sha256(os.fsencode(origin)).hexdigest()
        stale_bundle = bundle_dir / (project_id + '.bundle')
        stale_bundle.write_bytes(b'xfile-link-v1\n')
        stale_bundle.chmod(0o600)
        run('D', '-c', 'xfile.linkBackend=coordinator', '-C', repos['D'],
            'xfile', 'clone', '--all', expected=4)
        xf('D', 'clone', '--all')
        verify('D', 'xfdoc-secret', data)
        verify('D', 'parts-secret', b'another publisher')
        assert stale_bundle.read_bytes() == b'xfile-link-v1\n'
        assert not (repos['D'] / 'private').exists()
        assert not run('D', '-C', repos['D'], 'status', '--porcelain').stdout
        print('PASS Git-origin rendezvous: independent identities, two publishers, interactive selection, all sources, exact bytes')
        if sys.platform.startswith('linux'):
            lib = base / 'deny-outbound.so'
            fixture = Path(__file__).with_name('deny_outbound.c')
            subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-shared', '-fPIC',
                            str(fixture), '-ldl', '-o', str(lib)], check=True)
            envs['reverse']['LD_PRELOAD'] = str(lib)
            result = xf('reverse', 'clone', '--dir=xfdoc-secret')
            assert b'reverse direct' in result.stderr, result.stderr
            verify('reverse', 'xfdoc-secret', data)
            print('PASS receiver cannot dial outbound TCP: publisher-initiated transfer and SHA-256')
            xf('C', 'link', '--stop')
            envs['C']['LD_PRELOAD'] = str(lib)
            xf('C', 'link')
            failed = xf('reverse', 'clone', '--host=Second', '--all', expected=5)
            assert b'can receive TCP' in failed.stderr
            assert not (repos['reverse'] / 'parts-secret').exists()
            print('PASS both directions blocked: reported failure without a partial checkout')
        remote('config', 'receive.hideRefs', 'refs/xfile/v6/requests')
        try:
            result = xf('readonly', 'clone', '--all', expected=5)
            assert b'could not publish the access request' in result.stderr, result.stderr
            assert not (repos['readonly'] / 'xfdoc-secret').exists()
            assert b'xfdoc-secret' not in result.stderr and b'Second' not in result.stderr
        finally:
            remote('config', '--unset', 'receive.hideRefs')
        listing = remote('cat-file', '--batch-all-objects', '--batch-check=%(objecttype) %(objectsize)')
        assert all(int(line.split()[1]) < 65537 for line in listing.splitlines()), listing
        assert remote('for-each-ref', '--format=%(refname) %(objectname)', 'refs/heads', 'refs/tags') == before
        for who in ('A', 'B', 'C', 'D'):
            assert not run(who, '-C', repos[who], 'for-each-ref', 'refs/xfile').stdout
    assert not remote('for-each-ref', 'refs/xfile')
    print('PASS read-only denial, encrypted advertisement, unchanged branches/tags, no payload objects, withdrawal')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='xf-origin-dns-') as d:
        origin_dns(str(Path(sys.argv[1]).resolve()), Path(d).resolve())
    with tempfile.TemporaryDirectory(prefix='xf-origin-') as d:
        scenario(str(Path(sys.argv[1]).resolve()), Path(d).resolve())
