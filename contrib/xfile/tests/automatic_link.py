"""Verify bare link, explicit scope replay and account-level admission changes."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def exercise(git, legacy, root):
    origin = root / 'origin.git'
    base_env = {k: v for k, v in os.environ.items()
                if not k.startswith(('GIT_', 'XFILE_', 'XDG_'))}
    if sys.platform == 'darwin':
        # Isolated test homes must not leave entries in the user's login Keychain.
        base_env['XFILE_UNLOCK_BACKEND'] = 'file'
    for who in ('A', 'B'):
        (root / ('home-' + who)).mkdir(mode=0o700)

    def cmd(who, *args, rc=0, tool=git):
        env = dict(base_env, HOME=str(root / ('home-' + who)),
                   GIT_CONFIG_NOSYSTEM='1', GIT_TERMINAL_PROMPT='0')
        run = subprocess.run([tool, *map(str, args)], cwd=root, stdin=subprocess.DEVNULL,
                             env=env, capture_output=True, timeout=90)
        if run.returncode != rc:
            raise AssertionError((args, rc, run.returncode, run.stderr))
        return run

    pub = root / 'publisher'
    cmd('A', 'init', '--bare', '--quiet', origin)
    cmd('A', 'clone', '--quiet', origin, pub)

    def source(*args, **opts):
        return cmd('A', '-C', pub, 'xfile', *args, **opts)

    def register(name, *args, tool=git):
        directory = pub / name
        directory.mkdir()
        (directory / 'asset').write_text(name)
        source('add', *args, '--', name, tool=tool)

    def receive(label, *expected):
        repo = root / label
        cmd('B', 'clone', '--quiet', origin, repo)
        cmd('B', '-C', repo, 'xfile', 'clone', '--all')
        items = json.loads(cmd('B', '-C', repo, 'xfile', 'list', '--json').stdout)
        assert sorted((i['path'], i['state']) for i in items) == sorted((p, 'ready') for p in expected), items
        assert sorted(p.name for p in repo.iterdir() if p.name != '.git') == sorted(expected)
        for p in expected:
            assert (repo / p / 'asset').read_text() == p

    if legacy:
        # A real dev.6 checkout saved an exact selection before upgrading.
        old_pub = root / 'legacy-publisher'
        cmd('A', 'clone', '--quiet', origin, old_pub)
        for name in ('old-open', 'old-other'):
            (old_pub / name).mkdir()
            (old_pub / name / 'asset').write_text(name)
            cmd('A', '-C', old_pub, 'xfile', 'add', name, tool=legacy)
        cmd('A', '-C', old_pub, 'xfile', 'link', '--dir=old-open', tool=legacy)
        cmd('A', '-C', old_pub, 'xfile', 'link', '--stop', tool=legacy)
        cmd('A', '-C', old_pub, 'xfile', 'link')
        try:
            receive('upgraded-saved', 'old-open')
        finally:
            cmd('A', '-C', old_pub, 'xfile', 'link', '--stop')
        register('legacy', tool=legacy)
    register('local', '--local-only')
    register('one')
    (pub / 'standalone.bin').write_bytes(b'single file')
    source('add', '--', 'standalone.bin')
    source('add', '--', 'one/asset', rc=3)
    (pub / 'confidential').mkdir()
    register('confidential/child', '--local-only')
    source('add', '--', 'confidential', rc=3)
    source('add', '--', 'local')
    if legacy:
        source('add', '--', 'legacy')
        # The old reader must reject new authenticated registration metadata.
        source('list', rc=6, tool=legacy)
    try:
        source('link')
        assert b'already running with its current snapshots' in source('link').stdout
        receive('first', 'one')
        # Demoting the only shared record also invalidates the live group's
        # immutable grant, even though its file bytes did not change.
        source('add', '--local-only', '--', 'one')
        new = root / 'demoted'
        cmd('B', 'clone', '--quiet', origin, new)
        cmd('B', '-C', new, 'xfile', 'clone', '--all', rc=5)
        assert not (new / 'one').exists()
        source('link', '--stop')

        register('two')
        register('three')
        source('link')
        receive('recomputed', 'two', 'three')
        source('link', '--stop')

        source('link', '--dir=local')
        source('link', '--stop')
        # A failed explicit expansion must not silently take effect on a
        # later bare link. Test origin refusal on both launch paths.
        for label, flags in (('background', ()), ('foreground', ('--foreground',))):
            cmd('A', '-C', origin, 'config', 'receive.hideRefs', 'refs/xfile/v6/offers/')
            try:
                source('link', '--all', *flags, rc=5)
            finally:
                cmd('A', '-C', origin, 'config', '--unset', 'receive.hideRefs')
            source('link')
            receive('after-refused-' + label, 'local')
            source('link', '--stop')

        # Exercise the other half of activation on both launch paths: a
        # failed private scope commit must report its stage, withdraw the
        # new publisher and keep the old selection without claiming ready.
        markers = list((root / 'home-A').rglob('link-git-audience'))
        assert markers
        for flags in ((), ('--foreground',)):
            for marker in markers:
                Path(str(marker) + '.lock').touch(exist_ok=False)
            try:
                result = source('link', '--all', *flags, rc=7)
                assert b'unable to save XFile publication scope (create scope lock)' in result.stderr, result.stderr
                output = result.stdout + result.stderr
                assert b'Linked ' not in output and b'XFile link active' not in output, output
                assert not cmd('A', '-C', origin, 'for-each-ref', 'refs/xfile/v6/offers/').stdout.strip()
            finally:
                for marker in markers:
                    Path(str(marker) + '.lock').unlink()
        source('link')
        receive('saved', 'local')
        source('link', '--stop')
        (pub / 'local' / 'asset').write_text('changed private version')
        source('add', '--', 'local')
        source('link', rc=3)

        source('link', '--auto')
        receive('new-default', 'two', 'three')
        source('link', '--stop')

        key = cmd('B', '-C', new, 'xfile--service', 'identity', 'show').stdout.strip().decode()
        cmd('A', 'config', '--global', 'xfile.allowedDevice', key)
        source('link', rc=3)
        source('link', '--auto')
        receive('pinned', 'two', 'three')
        source('link', '--stop')
        cmd('A', 'config', '--global', '--unset', 'xfile.allowedDevice')
        source('link', rc=3)

        # A prior individual grant via the paired profile is never an
        # implicit origin-wide grant, including after its content is refreshed.
        config = root / 'paired-profile'
        config.write_text('workspace ' + os.urandom(16).hex() +
                          f'\nname A\nroot {pub}\nlisten tcp:127.0.0.1:40101\n' +
                          f'peer B {key} tcp:127.0.0.1:40102\n')
        config.chmod(0o600)
        cmd('A', '-C', pub, 'xfile--service', 'config', 'import', '--file', config)
        register('only-B', '--to=B')
        source('add', '--', 'only-B')
        source('link', '--auto')
        receive('no-individual-grants', 'two', 'three')
    finally:
        source('link', '--stop')
    print('PASS noninteractive default scope, private and overlapping entries, live demotion, '
          'restart, immutable explicit selection, explicit return to automatic and admission changes')
    if legacy:
        print('PASS legacy saved scope replays exactly; an unselected old directory stays private after ordinary refresh')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git', type=Path)
    parser.add_argument('--legacy-git', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='xf-auto-link-') as temp:
        exercise(str(args.git.resolve()), str(args.legacy_git.resolve()) if args.legacy_git else None,
                 Path(temp).resolve())
