#!/usr/bin/env python3
"""Opt-in acceptance with a real macOS user Keychain and an isolated XFile home.

Run on a dedicated macOS test account with its login keychain unlocked:
python3 keychain_native.py /absolute/path/to/git --use-disposable-user-keychain
"""
import argparse
import os
from pathlib import Path
import platform
import subprocess
import tempfile


def main(git, base):
    state = base / 'state'
    recovery = base / 'recovery'
    wrong = base / 'incorrect-recovery'
    for path in [recovery, wrong]:
        with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'wb') as f:
            f.write(os.urandom(32))
    env = {k: v for k, v in os.environ.items() if not k.startswith(('XFILE_', 'GIT_'))}
    env.update(XFILE_HOME=str(state), GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull)

    def cli(opts, backend='keychain', file=None, rc=0):
        local = dict(env, XFILE_UNLOCK_BACKEND=backend)
        if file:
            local['XFILE_UNLOCK_FILE'] = str(file)
        result = subprocess.run([git, '-C', str(base), 'xfile--service', *opts],
                                env=local, capture_output=True, text=True, timeout=60)
        assert result.returncode == rc, (opts, result.returncode, result.stderr)
        return result.stdout.strip()

    def remove_synthetic_item():
        marker = state / 'keychain-id'
        if marker.exists():
            account = marker.read_bytes().hex()
            assert len(account) == 32
            subprocess.run(['/usr/bin/security', 'delete-generic-password',
                            '-s', 'org.git-scm.xfile.wrap.v1', '-a', account],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)

    pub = cli(['identity', 'init'], 'file', recovery)
    assert len(pub) == 64
    identity = (state / 'identity').read_bytes()
    created = False
    try:
        cli(['keychain', 'import'], file=wrong, rc=4)
        cli(['keychain', 'import'], file=recovery)
        created = True
        assert cli(['identity', 'show']) == pub
        assert (state / 'identity').read_bytes() == identity
        cli(['keychain', 'import'], file=recovery)
        cli(['identity', 'show'], file=recovery, rc=4)
        remove_synthetic_item()
        created = False
        cli(['identity', 'init'], rc=4)
        cli(['keychain', 'import'], file=recovery)
        created = True
        assert cli(['identity', 'show']) == pub
    finally:
        if created:
            remove_synthetic_item()
    state = base / 'new-state'
    env['XFILE_HOME'] = str(state)
    created = False
    try:
        new = cli(['identity', 'init'])
        created = True
        assert len(new) == 64 and new != pub and cli(['identity', 'init']) == new
    finally:
        if created:
            remove_synthetic_item()
    print('PASS macOS real Keychain creation, import, loss, recovery and stable device identity')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git', type=Path)
    parser.add_argument('--use-disposable-user-keychain', action='store_true', required=True)
    args = parser.parse_args()
    if platform.system() != 'Darwin':
        raise SystemExit('requires macOS and a disposable, unlocked user login keychain')
    with tempfile.TemporaryDirectory() as tmp:
        main(str(args.git.resolve()), Path(tmp).resolve())
