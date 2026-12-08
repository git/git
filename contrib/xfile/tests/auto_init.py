#!/usr/bin/env python3
"""Exercise XFile first use in private temporary homes (Python 3.8+)."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
from threading import Barrier


DARWIN = sys.platform == 'darwin'


def run(git, repo, env, *args, rc=0):
    proc = subprocess.run(['git', '-C', str(repo), *args], executable=git, env=env, text=True,
                          stdin=subprocess.DEVNULL, capture_output=True, timeout=45)
    if proc.returncode != rc:
        raise RuntimeError('{}: expected {}, got {}\n{}'.format(
            ' '.join(args), rc, proc.returncode, proc.stderr))
    return proc.stdout.strip()


def user_env(home, file_mode=True):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(('GIT_', 'XFILE_', 'XDG_'))}
    env.update(HOME=str(home), GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
               GIT_TERMINAL_PROMPT='0')
    if DARWIN and file_mode:
        # HOME isolation alone does not isolate the macOS login Keychain.
        env['XFILE_UNLOCK_BACKEND'] = 'file'
    return env


def locations(home):
    return home / '.local/state/git-xfile', home / '.xfile-device-unlock'


def key_info(path):
    info = path.lstat()
    assert stat.S_ISREG(info.st_mode) and stat.S_IMODE(info.st_mode) == 0o600
    assert info.st_uid == os.geteuid() and info.st_nlink == 1 and info.st_size == 32
    return path.read_bytes()


def write_unlock(path):
    fd = os.open(str(path), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    with os.fdopen(fd, 'wb') as out:
        out.write(os.urandom(32))


def public_key(git, repo, env):
    pub = run(git, repo, env, 'xfile--service', 'identity', 'show')
    assert re.fullmatch('[0-9a-f]{64}', pub), 'expected exactly one device public key'
    return pub


def local_first_use(git, repo, home):
    env = user_env(home)
    state, unlock = locations(home)
    run(git, repo, env, 'status', '--short')
    run(git, repo, env, 'xfile', '--version')
    assert not state.exists() and not unlock.exists()
    (repo / 'xfdoc').mkdir()
    (repo / 'xfdoc' / 'assembly.step').write_bytes(b'CAD revision\n')
    assert not run(git, repo, env, 'xfile', 'add', '--', 'xfdoc')
    rows = json.loads(run(git, repo, env, 'xfile', 'list', '--json'))
    assert [(r['path'], r['kind'], r['bytes']) for r in rows] == [
        ('xfdoc', 'dir', len(b'CAD revision\n'))]
    run(git, repo, env, 'check-ignore', '-q', 'xfdoc/assembly.step')
    assert not run(git, repo, env, 'ls-files', '--', 'xfdoc')
    assert stat.S_IMODE(state.lstat().st_mode) == 0o700
    assert state.lstat().st_uid == os.geteuid() and not state.is_symlink()
    original_key = key_info(unlock)
    original_identity = (state / 'identity').read_bytes()
    pub = public_key(git, repo, env)
    assert run(git, repo, env, 'xfile--service', 'identity', 'init') == pub
    run(git, repo, env, 'xfile', 'add', '--to=unpaired', '--', 'xfdoc', rc=4)
    run(git, repo, env, 'xfile', 'list', '--available', rc=4)
    assert not (repo / '.git/xfile-binding').exists()
    assert key_info(unlock) == original_key
    assert (state / 'identity').read_bytes() == original_identity

    # Losing the key after publishing must never provision a replacement.
    saved = home / 'saved-unlock'
    unlock.rename(saved)
    run(git, repo, env, 'xfile', 'list', rc=4)
    run(git, repo, env, 'xfile--service', 'identity', 'init', rc=4)
    assert not unlock.exists() and (state / 'identity').read_bytes() == original_identity
    saved.rename(unlock)
    assert public_key(git, repo, env) == pub
    assert json.loads(run(git, repo, env, 'xfile', 'list', '--json')) == rows
    identity = state / 'identity'
    identity.rename(home / 'saved-identity')
    run(git, repo, env, 'xfile--service', 'identity', 'show', rc=4)
    run(git, repo, env, 'xfile', 'list', rc=4)
    assert not identity.exists() and key_info(unlock) == original_key
    (home / 'saved-identity').rename(identity)
    assert public_key(git, repo, env) == pub
    print('PASS direct add, modes, explicit grants, lost key/identity and recovery')
    return pub


def list_first(git, repo, home):
    env = user_env(home)
    assert json.loads(run(git, repo, env, 'xfile', 'list', '--json')) == []
    state, unlock = locations(home)
    assert (state / 'identity').is_file()
    key_info(unlock)
    print('PASS empty repository first list initializes the user and returns an empty JSON array')
    return public_key(git, repo, env)


def concurrent_first_use(git, repo, home):
    env = user_env(home)
    gate = Barrier(8)

    def first_use(_):
        gate.wait(timeout=15)
        return public_key(git, repo, env)

    with ThreadPoolExecutor(max_workers=8) as pool:
        keys = list(pool.map(first_use, range(8)))
    assert len(set(keys)) == 1
    assert public_key(git, repo, env) == keys[0]
    key_info(locations(home)[1])
    print('PASS eight concurrent first uses converge on a single device identity')
    return keys[0]


def alternate_state(git, repo, home):
    env = user_env(home)
    primary, unlock = locations(home)
    alternate = home / '.git-xfile-state'
    primary.parent.mkdir(parents=True)
    primary.parent.chmod(0o775)
    explicit = dict(env, XFILE_HOME=str(primary))
    run(git, repo, explicit, 'xfile--service', 'identity', 'show', rc=4)
    assert not alternate.exists() and not unlock.exists()
    pub = concurrent_first_use(git, repo, home)
    original = (alternate / 'identity').read_bytes()
    assert stat.S_IMODE(alternate.stat().st_mode) == 0o700
    assert not primary.exists() and stat.S_IMODE(primary.parent.stat().st_mode) == 0o775
    primary.parent.chmod(0o755)
    assert public_key(git, repo, env) == pub

    primary.mkdir(mode=0o700)
    run(git, repo, env, 'xfile--service', 'identity', 'show', rc=4)
    assert not list(primary.iterdir()) and (alternate / 'identity').read_bytes() == original
    assert public_key(git, repo, dict(env, XFILE_HOME=str(alternate))) == pub
    primary.rmdir()
    nested = alternate / 'nested'
    nested.mkdir()
    run(git, nested, env, 'init', '--quiet', '--template=')
    run(git, nested, env, 'xfile', 'list', rc=4)
    assert (alternate / 'identity').read_bytes() == original
    print('PASS fallback first-use serialization, stable selection, ambiguity, explicit paths and checkout containment')


def legacy_upgrade(git, old_git, repo, home):
    state, unlock = locations(home)
    state.mkdir(mode=0o700, parents=True)
    write_unlock(unlock)
    env = user_env(home, file_mode=False)
    old_env = dict(env, XFILE_HOME=str(state), XFILE_UNLOCK_BACKEND='file',
                   XFILE_UNLOCK_FILE=str(unlock))
    pub = run(old_git, repo, old_env, 'xfile--service', 'identity', 'init')
    (repo / 'legacy.step').write_bytes(b'legacy content')
    run(old_git, repo, old_env, 'xfile', 'add', '--local-only', '--', 'legacy.step')
    before = run(old_git, repo, old_env, 'xfile', 'list', '--json')
    saved = ((state / 'identity').read_bytes(), key_info(unlock))
    assert public_key(git, repo, env) == pub
    assert run(git, repo, env, 'xfile', 'list', '--json') == before
    assert saved == ((state / 'identity').read_bytes(), key_info(unlock))
    assert not (state / 'keychain-id').exists()
    print('PASS {} explicit identity and published data reopened without exports'.format(
        run(old_git, repo, old_env, 'xfile', '--version')))


def legacy_vault_only(git, old_git, repo, home, separate=False):
    state, unlock = locations(home)
    state.mkdir(mode=0o700, parents=True)
    write_unlock(unlock)
    env = user_env(home, file_mode=False)
    if separate:
        env['XFILE_VAULT_DIR'] = str(home / 'external-vault')
    old_env = dict(env, XFILE_HOME=str(state), XFILE_UNLOCK_FILE=str(unlock),
                   XFILE_UNLOCK_BACKEND='file')
    (repo / 'vault-only.step').write_bytes(b'legacy without device identity')
    run(old_git, repo, old_env, 'xfile', 'add', '--local-only', '--', 'vault-only.step')
    before = run(old_git, repo, old_env, 'xfile', 'list', '--json')
    assert [entry['path'] for entry in json.loads(before)] == ['vault-only.step']
    assert not (state / 'identity').exists()
    saved = key_info(unlock)
    assert run(git, repo, env, 'xfile', 'list', '--json') == before
    run(git, repo, env, 'xfile--service', 'identity', 'show', rc=4)
    assert not (state / 'identity').exists() and key_info(unlock) == saved
    location = 'separate' if separate else 'default'
    print('PASS original dev.2 {} local-only vault remains readable with no identity minted'.format(location))


def custom_key_upgrade(git, old_git, repo, home):
    env = user_env(home, file_mode=False)
    state, default_key = locations(home)
    state.mkdir(mode=0o700, parents=True)
    custom = home / 'private-wrap'
    write_unlock(custom)
    old_env = dict(env, XFILE_HOME=str(state), XFILE_UNLOCK_FILE=str(custom),
                   XFILE_UNLOCK_BACKEND='file')
    pub = run(old_git, repo, old_env, 'xfile--service', 'identity', 'init')
    (repo / 'custom.step').write_bytes(b'protected by custom path')
    run(old_git, repo, old_env, 'xfile', 'add', '--local-only', '--', 'custom.step')
    before = run(old_git, repo, old_env, 'xfile', 'list', '--json')
    saved = ((state / 'identity').read_bytes(), key_info(custom))
    run(git, repo, env, 'xfile', 'list', rc=4)
    assert not default_key.exists()
    override = dict(env, XFILE_UNLOCK_FILE=str(custom))
    assert public_key(git, repo, override) == pub
    assert run(git, repo, override, 'xfile', 'list', '--json') == before
    assert saved == ((state / 'identity').read_bytes(), key_info(custom))
    print('PASS an explicit nondefault unlock file reopens the original identity and data')


def unsafe_state(git, repo, home):
    state, unlock = locations(home)
    env = user_env(home)
    state.mkdir(mode=0o700, parents=True)
    state.chmod(0o755)
    run(git, repo, env, 'xfile', 'list', rc=4)
    assert not unlock.exists() and not (state / 'identity').exists()
    state.chmod(0o700)
    target = home / 'other-file'
    target.write_bytes(os.urandom(32))
    target.chmod(0o600)
    unlock.symlink_to(target)
    original = key_info(target)
    run(git, repo, env, 'xfile--service', 'identity', 'init', rc=4)
    assert unlock.is_symlink() and target.read_bytes() == original
    unlock.unlink()
    os.link(target, unlock)
    run(git, repo, env, 'xfile--service', 'identity', 'init', rc=4)
    assert target.read_bytes() == original and not (state / 'identity').exists()
    unlock.unlink()
    target.rename(unlock)
    unlock.chmod(0o644)
    run(git, repo, env, 'xfile--service', 'identity', 'init', rc=4)
    assert unlock.read_bytes() == original and not (state / 'identity').exists()
    unlock.unlink()
    override = home / 'absent-explicit-key'
    run(git, repo, dict(env, XFILE_UNLOCK_FILE=str(override)),
        'xfile', 'list', rc=4)
    assert not override.exists() and not unlock.exists()
    print('PASS unsafe state, linked or exposed unlock file and missing explicit override rejected')


def repo_overlap(git, repo, home):
    env = dict(user_env(home), XFILE_VAULT_DIR=str(home / 'vault'),
               XFILE_HOME=str(repo / 'unsafe-state'))
    for command in [('xfile', 'list'), ('xfile--service', 'identity', 'init')]:
        run(git, repo, env, *command, rc=4)
        assert not (repo / 'unsafe-state').exists()
        assert not locations(home)[1].exists()

    inside = repo / 'unsafe-home'
    inside.mkdir(mode=0o700)
    env.update(HOME=str(inside), XFILE_HOME=str(home / 'external-state'))
    for command in [('xfile', 'list'), ('xfile--service', 'identity', 'init')]:
        run(git, repo, env, *command, rc=4)
        assert not locations(inside)[1].exists()
        assert not (home / 'external-state/identity').exists()
    print('PASS custom vault cannot put default credentials or state in the current checkout')


def native_keychain(git, repo, home):
    # Only ever invoked on explicit opt-in from a disposable macOS account.
    state, unlock = locations(home)
    env = user_env(home, file_mode=False)
    marker = state / 'keychain-id'
    try:
        pub = public_key(git, repo, env)
        assert public_key(git, repo, env) == pub
        assert marker.is_file() and not unlock.exists()
    finally:
        if marker.is_file():
            account = marker.read_bytes()
            assert len(account) == 16
            subprocess.run(['/usr/bin/security', 'delete-generic-password',
                            '-s', 'org.git-scm.xfile.wrap.v1', '-a', account.hex()],
                           stdout=subprocess.DEVNULL, check=True, timeout=30)
    run(git, repo, env, 'xfile--service', 'identity', 'show', rc=4)
    assert not unlock.exists()
    print('PASS fresh macOS default uses native Keychain and refuses fallback after OS item loss')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git', type=Path)
    parser.add_argument('--old-git', type=Path, help='dev.2 or dev.3 binary for the matching upgrade fixture')
    parser.add_argument('--use-disposable-user-keychain', action='store_true',
                        help='also test default Keychain selection on a dedicated macOS test account')
    args = parser.parse_args()
    if args.use_disposable_user_keychain and not DARWIN:
        parser.error('the native Keychain test requires macOS')
    git = str(args.git.resolve())
    old_git = str((args.old_git or args.git).resolve())
    with tempfile.TemporaryDirectory() as temp:
        base = Path(temp).resolve()

        def fixture(name):
            home = base / (name + '-home')
            home.mkdir(mode=0o700)
            repo = base / (name + '-repo')
            repo.mkdir()
            run(git, repo, user_env(home), 'init', '--quiet', '--template=')
            return repo, home

        first = local_first_use(git, *fixture('local'))
        second = list_first(git, *fixture('list'))
        third = concurrent_first_use(git, *fixture('concurrent'))
        alternate_state(git, *fixture('fallback'))
        assert len({first, second, third}) == 3
        legacy_upgrade(git, old_git, *fixture('legacy'))
        custom_key_upgrade(git, old_git, *fixture('custom'))
        if args.old_git:
            repo, home = fixture('version-upgrade')
            env = user_env(home)
            old_version = run(old_git, repo, env, 'xfile', '--version')
            if old_version not in ('git xfile 1.4-dev.2', 'git xfile 1.4-dev.3'):
                parser.error('the upgrade fixtures support dev.2 and dev.3')
            if old_version.endswith('dev.3'):
                directory = repo / 'xfdoc'
                directory.mkdir()
                (directory / 'part.step').write_bytes(b'dev.3 local-only publication')
                run(old_git, repo, env, 'xfile', 'add', '--', 'xfdoc')
                before = run(old_git, repo, env, 'xfile', 'list', '--json')
                pub = public_key(old_git, repo, env)
                assert public_key(git, repo, env) == pub
                assert run(git, repo, env, 'xfile', 'list', '--json') == before
                assert run(git, repo, env, 'check-ignore', 'xfdoc/') == 'xfdoc/'
                print('PASS dev.3 default identity, published directory and exclusion survive upgrade')
        if args.old_git and old_version.endswith('dev.2'):
            legacy_vault_only(git, old_git, *fixture('vault-only'))
            legacy_vault_only(git, old_git, *fixture('separate-vault-only'), separate=True)
        unsafe_state(git, *fixture('unsafe'))
        repo_overlap(git, *fixture('overlap'))
        if args.use_disposable_user_keychain:
            native_keychain(git, *fixture('native'))
        elif DARWIN:
            print('SKIP native Keychain: pass --use-disposable-user-keychain on a dedicated account')


if __name__ == '__main__':
    main()
