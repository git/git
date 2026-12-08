"""Exercise two unconfigured Linux devices inside a Windows WSL 2 distribution."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from e2e import digest
from invitations import Terminal


def check(git, base):
    origin = base / 'origin.git'
    homes, repos, envs = {}, {}, {}
    clean_env = {k: v for k, v in os.environ.items()
                 if not k.startswith(('GIT_', 'XFILE_', 'XDG_'))}
    for who in ('A', 'B'):
        homes[who] = base / ('home-' + who)
        homes[who].mkdir(mode=0o700)
        repos[who] = base / ('checkout-' + who)
        envs[who] = dict(clean_env, HOME=str(homes[who]), GIT_CONFIG_NOSYSTEM='1',
                         GIT_AUTHOR_NAME='XFile test', GIT_AUTHOR_EMAIL='xfile@example.invalid',
                         GIT_COMMITTER_NAME='XFile test', GIT_COMMITTER_EMAIL='xfile@example.invalid',
                         LC_ALL='C')

    def run(who, *args):
        return subprocess.run([git, *map(str, args)], cwd=base, env=envs[who],
                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              check=True, timeout=120).stdout.strip()

    def select_all(who, verb, prompt):
        term = Terminal([git, '-C', repos[who], 'xfile', verb], envs[who])
        try:
            menu = term.expect(prompt, timeout=120).group()
            if b'xfdoc' not in menu:
                raise RuntimeError('xfdoc was missing from the ' + verb + ' menu')
            term.send(b'all')
            term.finish()
        finally:
            term.close()

    run('A', 'init', '--bare', '--quiet', '--template=', origin)
    run('A', 'init', '--quiet', '--template=', repos['A'])
    run('A', '-C', repos['A'], 'remote', 'add', 'origin', origin)
    (repos['A'] / 'README').write_text('code shared through Git\n')
    run('A', '-C', repos['A'], 'add', 'README')
    run('A', '-C', repos['A'], 'commit', '--quiet', '-m', 'seed')
    run('A', '-C', repos['A'], 'push', '--quiet', 'origin', 'HEAD')
    run('B', 'clone', '--quiet', '--template=', origin, repos['B'])

    asset = Path('xfdoc/fixture.step')
    source = repos['A'] / asset
    source.parent.mkdir()
    source.write_bytes(os.urandom(8 * 1024 * 1024 + 1))
    expected = digest(source)
    run('A', '-C', repos['A'], 'xfile', 'add', '--', 'xfdoc')
    select_all('A', 'link', rb"(?s).*?directory number, 'all'")
    try:
        select_all('B', 'clone', rb'(?s).*?Select directory number')
        received = repos['B'] / asset
        state = json.loads(run('B', '-C', repos['B'], 'xfile', 'list', '--json'))
        if not any(row['path'] == 'xfdoc' and row['state'] == 'ready' for row in state):
            raise RuntimeError('the receiving checkout never reached ready')
        if digest(received) != expected or run('B', '-C', repos['B'], 'ls-files', '--', asset):
            raise RuntimeError('received content failed SHA-256 or index isolation')
        run('B', '-C', repos['B'], 'check-ignore', '--quiet', '--', asset)
        keys = {run(who, '-C', repos[who], 'xfile--service', 'identity', 'show') for who in repos}
        if len(keys) != 2:
            raise RuntimeError('the two checkouts used the same device identity')
        print(json.dumps({'case': 'two unconfigured XFile devices', 'kernel': os.uname().release,
                          'bytes': received.stat().st_size, 'sha256': expected, 'state': 'ready'}))
    finally:
        run('A', '-C', repos['A'], 'xfile', 'link', '--stop')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git', type=Path, help='path to the built XFile Linux Git')
    args = parser.parse_args()
    if os.uname().sysname != 'Linux':
        parser.error('run inside the Linux distribution')
    home = Path.home().resolve()
    filesystem = subprocess.check_output(['stat', '-f', '-c', '%T', home], text=True).strip()
    if filesystem in ('9p', 'drvfs', 'ntfs', 'ntfs3', 'fuseblk', 'cifs', 'msdos'):
        parser.error('use a home directory on the Linux filesystem in the distribution')
    with tempfile.TemporaryDirectory(prefix='xfile-wsl-test-', dir=home) as temp:
        check(str(args.git.resolve(strict=True)), Path(temp))
