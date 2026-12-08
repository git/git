"""Exercise recipient pinning, catalog authentication, lease and challenge binding."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def scenario(git, base):
    origin = base / 'origin.git'
    envs = {}
    for who in ('A', 'B', 'C'):
        home = base / ('home-' + who)
        home.mkdir(mode=0o700)
        env = {k: v for k, v in os.environ.items() if not k.startswith(('GIT_', 'XFILE_', 'XDG_'))}
        env.update(HOME=str(home), XDG_CONFIG_HOME=str(home / '.config'),
                   GIT_CONFIG_NOSYSTEM='1', GIT_TERMINAL_PROMPT='0',
                   GIT_AUTHOR_NAME='test', GIT_COMMITTER_NAME='test',
                   GIT_AUTHOR_EMAIL='test@example.invalid', GIT_COMMITTER_EMAIL='test@example.invalid',
                   XFILE_UNLOCK_BACKEND='file')
        envs[who] = env

    def run(who, *args, rc=0, data=None, diagnostic=None):
        result = subprocess.run([git, *map(str, args)], cwd=base,
                                env=envs[who], input=data or b'', capture_output=True, timeout=80)
        if result.returncode != rc:
            raise AssertionError((args, rc, result.returncode, result.stderr[-1600:]))
        if diagnostic is not None:
            assert diagnostic in result.stderr, (args, result.stderr)
        if not rc and args[-2:] == ('clone', '--all'):
            assert b'publisher announcement expired' not in result.stderr, result.stderr
        return result.stdout.strip()

    def origin_cmd(*args, **opts):
        return run('A', '-C', origin, *args, **opts)

    def client(who, repo, rc=0, diagnostic=None):
        return run(who, '-C', base / repo, 'xfile', 'clone', '--all', rc=rc,
                   diagnostic=diagnostic)

    def wait(predicate):
        deadline = time.monotonic() + 10
        while not predicate():
            if time.monotonic() > deadline:
                raise AssertionError('timed out waiting for the test receive hook')
            time.sleep(.05)

    run('A', 'init', '--bare', '-q', origin)
    run('A', 'clone', '-q', origin, base / 'A')
    (base / 'A' / 'README').write_text('code\n')
    run('A', '-C', base / 'A', 'add', 'README')
    run('A', '-C', base / 'A', 'commit', '-qm', 'seed')
    run('A', '-C', base / 'A', 'push', '-q', 'origin', 'HEAD')
    for name in ('B', 'B2', 'C'):
        run(name[0], 'clone', '-q', origin, base / name)
    for who in envs:
        run(who, 'config', '--global', 'xfile.stun', 'off')
    recipient = run('B', 'xfile--service', 'identity', 'init').decode()
    denied = run('C', 'xfile--service', 'identity', 'init').decode()
    run('A', 'config', '--global', 'xfile.allowedDevice', recipient)
    content = b'privateCAD-do-not-store-on-origin' * 64
    scope = 'private-design-scope'
    file = Path(scope) / 'secret.step'
    (base / 'A' / scope).mkdir()
    (base / 'A' / file).write_bytes(content)
    run('A', '-C', base / 'A', 'xfile', 'add', '--local-only', '--', scope)

    # This local bare server records the first grant OID. At the end it
    # holds that valid old grant in place while B starts another clone.
    hooks = origin / 'hooks'
    hooks.mkdir(exist_ok=True)
    log = origin / ('captured-' + recipient)
    denial = origin / ('captured-' + denied)
    request_seen = origin / 'request-seen'
    block = origin / 'hold-grant'
    for name, body in {
        'post-receive': '''while read old new ref; do
case "$ref" in
 refs/xfile/v6/requests/*) echo received >>request-seen ;;
 refs/xfile/v6/grants/*)
 case "$new" in *[1-9a-f]*)
  path="captured-${ref##*/}"
  printf '%s %s\\n' "$ref" "$new" >"$path.tmp" && mv "$path.tmp" "$path" ;;
 esac ;;
esac
done
''',
        'pre-receive': '''while read old new ref; do
case "$ref" in refs/xfile/v6/grants/*)
 if test -f hold-grant; then exit 1; fi ;;
esac
done
''',
    }.items():
        hook = hooks / name
        hook.write_text('#!/bin/sh\n' + body)
        hook.chmod(0o700)

    run('A', '-C', base / 'A', 'xfile', 'link', '--name=PrivateAlias', '--dir=' + scope)
    try:
        offer = origin_cmd('for-each-ref', '--format=%(refname)', 'refs/xfile/v6/offers/').decode()
        original = origin_cmd('rev-parse', offer).decode()
        # Preserve binary trailing whitespace. cat-file --batch is exercised
        # by the product; this independent test reads the raw blob.
        packet = subprocess.check_output([git, '-C', str(origin), 'cat-file', 'blob', original])
        assert packet[:4] == b'X6Of' and b'PrivateAlias' not in packet and scope.encode() not in packet

        def replace(data):
            oid = origin_cmd('hash-object', '-w', '--stdin', data=data).decode()
            origin_cmd('update-ref', offer, oid)
            return oid

        expired = bytearray(packet)
        expired[4:12] = (int(time.time()) - 600).to_bytes(8, 'big')
        expired_oid = replace(expired)
        client('B', 'B', rc=5, diagnostic=b'publisher announcement expired')
        assert not request_seen.exists() and not (base / 'B' / file).exists()
        ahead = bytearray(packet)
        ahead[4:12] = (int(time.time()) + 600).to_bytes(8, 'big')
        replace(ahead)
        client('B', 'B', rc=5, diagnostic=b'publisher announcement is ahead of this clock')
        assert not request_seen.exists()
        origin_cmd('update-ref', offer, original)

        # Unknown writer can submit a request but the owner seals a denial.
        client('C', 'C', rc=5, diagnostic=b'publisher explicitly denied this device')
        assert not (base / 'C' / file).exists()
        wait(denial.exists)
        assert request_seen.exists()
        denied_oid = denial.read_text().split()[1]
        assert origin_cmd('cat-file', '-s', denied_oid) == b'73'

        corrupted = bytearray(packet)
        corrupted[-1] ^= 1
        replace(corrupted)
        client('B', 'B', rc=5)
        assert not (base / 'B' / file).exists()
        origin_cmd('update-ref', offer, original)
        wait(log.exists)
        log.unlink()

        # A different owner leaving an expired offer must not hide a live
        # publisher or print a misleading error during successful discovery.
        stale_ref = offer.rsplit('/', 1)[0] + '/' + denied
        origin_cmd('update-ref', stale_ref, expired_oid)
        try:
            client('B', 'B')
        finally:
            origin_cmd('update-ref', '-d', stale_ref)
        assert (base / 'B' / file).read_bytes() == content
        wait(log.exists)
        grant_ref, old_grant = log.read_text().split()
        assert grant_ref.endswith('/' + recipient)
        # Keep the offer valid throughout. B uses the same long-term device
        # key and publisher generation, but a different receiving checkout.
        # A's data service remains up and already recognizes B. Acceptance
        # of the old grant would incorrectly download the real file.
        block.touch()
        origin_cmd('update-ref', grant_ref, old_grant)
        trace = base / 'receiver-trace'
        env = dict(envs['B'], GIT_TRACE2_EVENT=str(trace))
        proc = subprocess.Popen([git, '-C', str(base / 'B2'), 'xfile', 'clone', '--all'],
                                env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        try:
            def ignored_old_grant():
                if proc.poll() is not None:
                    raise AssertionError(('receiver exited early', proc.returncode, proc.stderr.read()))
                if not trace.exists():
                    return False
                # A new grant lookup after fetching the old grant proves
                # this client rejected it and remains in the grant loop.
                fetched, polled_again = False, False
                for line in trace.read_bytes().splitlines():
                    try:
                        event = json.loads(line)
                    except ValueError:
                        continue  # Trace may be read during an append.
                    args = event.get('argv', [])
                    if event.get('event') != 'start':
                        continue
                    if 'fetch' in args and any(arg.startswith(grant_ref + ':') for arg in args):
                        fetched = True
                    if fetched and 'ls-remote' in args and grant_ref in args:
                        polled_again = True
                return polled_again

            wait(ignored_old_grant)
            assert not (base / 'B2' / file).exists()
            block.unlink()
            stdout, stderr = proc.communicate(timeout=65)
            assert proc.returncode == 0, (proc.returncode, stdout, stderr)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()

        assert (base / 'B2' / file).read_bytes() == content
    finally:
        if block.exists():
            block.unlink()
        run('A', '-C', base / 'A', 'xfile', 'link', '--stop')
    print('PASS pinned writer ACL, expired offer, encrypted catalog tamper rejection, fresh-challenge grant replay rejection and recovery')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='xf-git-mail-security-') as tmp:
        scenario(str(Path(sys.argv[1]).resolve()), Path(tmp))
