#!/usr/bin/env python3
"""Linux native test of mounted filesystem boundaries for XFile staging.

Run: python3 tests/volumes.py /path/to/git /path/on/project-volume /dev/shm
The two directory arguments must have different st_dev values.
"""
import argparse
import errno
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import threading

from e2e import check, evidence, suite, write_private


def test_volumes(git, base, roots, envs, keys, endpoints, workspace, device, server):
    private_mount = Path(OTHER_MOUNT)
    check(base.stat().st_dev != private_mount.stat().st_dev, 'test mounts must have different device IDs')
    name = 'cross-volume-fixture.bin'
    payload = os.urandom(23457)
    (roots['A'] / name).write_bytes(payload)
    device('A', 'xfile', 'add', '--to=B', '--', name)
    with tempfile.TemporaryDirectory(dir=private_mount, prefix='xf-identity-') as tmp:
        cross_home = Path(tmp).resolve()
        for file in Path(envs['B']['XFILE_HOME']).iterdir():
            if file.is_file():
                shutil.copy2(file, cross_home / file.name)
        env = dict(envs['B'], XFILE_HOME=str(cross_home))
        env.pop('XFILE_VAULT_DIR', None)
        other_file = cross_home / 'volume-test'
        other_file.write_text('synthetic')
        try:
            os.rename(other_file, base / 'volume-test')
        except OSError as error:
            check(error.errno == errno.EXDEV, 'cross-device rename expected')
        else:
            raise AssertionError('mounts did not reject cross-device rename')
        other_file.unlink()

        def client(args, config=env):
            return subprocess.run([git, '-C', str(roots['B']), *args], env=config,
                                  capture_output=True, timeout=20)

        # A TCP listener counts preflight effects. Its address is imported
        # for the original authenticated A identity only for this check.
        observed = []
        stop = threading.Event()
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen(5)
            listener.settimeout(.05)
            new_address = f'tcp:127.0.0.1:{listener.getsockname()[1]}'
            alternate = base / 'profile-B-probe'
            original = base / 'profile-B'
            write_private(alternate, original.read_bytes().replace(endpoints['A'].encode(), new_address.encode()))
            imported = client(['xfile--service', 'config', 'import', '--file', str(alternate)])
            check(imported.returncode == 0, imported.stderr.decode())

            def count_connections():
                while not stop.is_set():
                    try:
                        conn, _ = listener.accept()
                    except (socket.timeout, TimeoutError):
                        continue
                    observed.append(1)
                    conn.close()

            counter = threading.Thread(target=count_connections, daemon=True)
            counter.start()
            try:
                refused = client(['xfile', 'clone', '--host=A', '--file=' + name])
                check(refused.returncode == 7, f'preflight returned {refused.returncode}: {refused.stderr!r}')
            finally:
                stop.set()
                counter.join(timeout=1)
            check(not observed, 'preflight should run before peer discovery/connection')
            check(not (roots['B'] / name).exists(), 'preflight should retain the original filesystem')
            evidence('cross-filesystem-preflight', git_exit=refused.returncode,
                     observed_connections=len(observed), project_dev=base.stat().st_dev,
                     identity_dev=cross_home.stat().st_dev)
        restored_profile = client(['xfile--service', 'config', 'import', '--file', str(original)])
        check(restored_profile.returncode == 0, restored_profile.stderr.decode())
        vault = base / 'B-vault-on-project-volume'
        vault.mkdir(mode=0o700)
        config = dict(env, XFILE_VAULT_DIR=str(vault))
        got = client(['xfile', 'clone', '--host=A', '--file=' + name], config)
        check(got.returncode == 0, f'retrieval with selected local volume failed: {got.stderr!r}')
        check((roots['B'] / name).read_bytes() == payload, 'cross-home restored file mismatch')
        check(any(vault.rglob('v-*')), 'encrypted blob must be stored in the selected project-volume vault')
        check(not any(cross_home.rglob('v-*')), 'identity directory must not contain the fetched object')
        evidence('separate-identity-selected-vault', status='pass', bytes=len(payload))
        device('A', 'xfile', 'del', '--', name)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('git', type=Path)
    p.add_argument('project_mount', type=Path)
    p.add_argument('other_mount', type=Path)
    a = p.parse_args()
    OTHER_MOUNT = a.other_mount.resolve()
    with tempfile.TemporaryDirectory(dir=a.project_mount.resolve(), prefix='xf-vols-') as d:
        suite(str(a.git.resolve()), Path(d), extra=test_volumes)
