"""Exercise publisher lease recovery against a real bare origin on Linux."""
import os
from pathlib import Path
import shlex
import signal
import subprocess
import sys
import tempfile
import time


def clock_fixture(base):
    # Advance wall time for these two devices, keeping process timeouts real.
    source = r'''
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
int gettimeofday(struct timeval *tv, void *unused)
{
    char buf[12] = { 0 };
    struct timespec real;
    const char *path = getenv("XF_TEST_WALL_CLOCK");
    int fd = path ? open(path, O_RDONLY) : -1;
    if (clock_gettime(CLOCK_REALTIME, &real))
        return -1;
    if (fd >= 0) {
        if (read(fd, buf, sizeof(buf) - 1) > 0)
            real.tv_sec += atoi(buf);
        close(fd);
    }
    tv->tv_sec = real.tv_sec;
    tv->tv_usec = real.tv_nsec / 1000;
    return 0;
}
'''
    lib = base / 'clock.so'
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-shared', '-fPIC',
                    '-x', 'c', '-', '-o', str(lib)], input=source.encode(), check=True)
    return str(lib)


def scenario(git, base):
    origin, hidden = base / 'origin.git', base / 'offline.git'
    clock = base / 'clock'
    lib = clock_fixture(base)
    envs = {}
    for who in ('A', 'B'):
        home = base / ('home-' + who)
        home.mkdir(mode=0o700)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(('GIT_', 'XFILE_', 'XDG_'))}
        env.update(HOME=str(home), GIT_CONFIG_NOSYSTEM='1', GIT_TERMINAL_PROMPT='0',
                   LD_PRELOAD=lib, XF_TEST_WALL_CLOCK=str(clock))
        envs[who] = env

    def run(who, *args, data=None):
        result = subprocess.run([git, *map(str, args)], env=envs[who], cwd=base,
                                capture_output=True, input=data, timeout=60)
        if result.returncode:
            raise RuntimeError((args, result.returncode, result.stderr))
        return result.stdout.strip()

    def wait(predicate, text):
        deadline = time.monotonic() + 25
        while not predicate():
            if time.monotonic() >= deadline:
                raise RuntimeError(text)
            time.sleep(.1)

    def direct_worker(supervisor):
        # At startup the only threaded child is the direct data worker.
        for status in Path('/proc').glob('[0-9]*/status'):
            try:
                fields = dict(line.split(':', 1) for line in status.read_text().splitlines()
                              if ':' in line)
            except (FileNotFoundError, PermissionError, ProcessLookupError):
                continue
            if int(fields['PPid']) == supervisor and int(fields['Threads']) >= 2:
                return status.parent.name
        return None

    def process_state(pid):
        try:
            return (Path('/proc') / str(pid) / 'stat').read_text().rsplit(')', 1)[1].split()[0]
        except FileNotFoundError:
            return None

    run('A', 'init', '--bare', '--quiet', origin)
    for who in envs:
        run(who, 'clone', '--quiet', origin, base / who)
        run(who, 'config', '--global', 'xfile.stun', 'off')
    (base / 'A' / 'xfdoc').mkdir()
    content = b'private-test-file' * 1024
    (base / 'A' / 'xfdoc' / 'cad.step').write_bytes(content)
    run('A', '-C', base / 'A', 'xfile', 'add', '--', 'xfdoc')

    for attempt, boundary in enumerate(('replacement', 'stop', 'withdrawal')):
        log = base / ('log-' + boundary)
        with log.open('wb') as record:
            proc = subprocess.Popen([git, '-C', str(base / 'A'), 'xfile', 'link',
                                     '--foreground', '--all'],
                                    env=envs['A'], cwd=base, stdin=subprocess.DEVNULL,
                                    stdout=record, stderr=record)
        try:
            wait(lambda: b'XFile link active' in log.read_bytes(), 'publisher startup')
            ref = run('A', '-C', origin, 'for-each-ref', '--format=%(refname)',
                      'refs/xfile/v6/offers').decode()
            old = run('A', '-C', origin, 'rev-parse', ref)
            if attempt == 0:
                packet = run('A', '-C', origin, 'cat-file', 'blob', ref)
                wait(lambda: direct_worker(proc.pid), 'direct data worker startup')
                worker = direct_worker(proc.pid)
                # Stall the control process as during remote Git I/O. Its data
                # worker must independently close every connection at expiry.
                os.kill(proc.pid, signal.SIGSTOP)
                try:
                    wait(lambda: process_state(proc.pid) == 'T', 'supervisor suspended')
                    origin.rename(hidden)
                    clock.write_text('240')
                    wait(lambda: process_state(worker) in (None, 'Z'), 'expired data worker')
                finally:
                    os.kill(proc.pid, signal.SIGCONT)
                wait(lambda: b'pausing transfers' in log.read_bytes(), 'expiry while offline')
                hidden.rename(origin)
                wait(lambda: b'accepting fresh device requests' in log.read_bytes(), 'reconnect')
                new = run('A', '-C', origin, 'cat-file', 'blob', ref)
                assert new[:4] == packet[:4] == b'X6Of' and new[12:28] != packet[12:28]
                run('B', '-C', base / 'B', 'xfile', 'clone', '--all')
                assert (base / 'B' / 'xfdoc' / 'cad.step').read_bytes() == content

            origin.rename(hidden)
            clock.write_text(str((attempt + 2) * 240))
            pauses = 2 if attempt == 0 else 1
            wait(lambda: log.read_bytes().count(b'pausing transfers') == pauses, 'second outage')
            if boundary == 'replacement':
                replacement = run('A', '-C', hidden, 'hash-object', '-w', '--stdin', data=b'replaced')
                run('A', '-C', hidden, 'update-ref', ref, replacement.decode())
                hidden.rename(origin)
                assert proc.wait(timeout=25) == 3
                assert run('A', '-C', origin, 'rev-parse', ref) == replacement
            elif boundary == 'stop':
                run('A', '-C', base / 'A', 'xfile', 'link', '--stop')
                assert proc.wait(timeout=15) == 0
                hidden.rename(origin)
                assert run('A', '-C', origin, 'rev-parse', ref) == old
            else:
                run('A', '-C', base / 'A', 'xfile', 'del', '--', 'xfdoc')
                run('A', '-C', base / 'A', 'xfile', 'add', '--', 'xfdoc')
                assert proc.wait(timeout=25) == 3
                assert b'previously authorized directory selection changed' in log.read_bytes()
                hidden.rename(origin)
                assert run('A', '-C', origin, 'rev-parse', ref) == old
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
    print('PASS data worker closes on lease expiry during supervisor stall; expired publisher reconnects after origin outage, rotates incarnation, '
          'serves fresh grants, respects replacement, explicit stop and withdrawal/re-add')


if __name__ == '__main__':
    if not sys.platform.startswith('linux'):
        print('SKIP accelerated publisher-lease test requires Linux clock fixture')
    else:
        with tempfile.TemporaryDirectory() as work:
            scenario(str(Path(sys.argv[1]).resolve()), Path(work).resolve())
