"""Linux fault injection for forked publisher startup; not a macOS Keychain test."""
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time


def fork_fixture(base):
    # Reset the process identity at exec. Only fork-without-exec descendants
    # are denied a second identity read, as with an unavailable OS key backend.
    source = r'''
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
static pid_t original;
__attribute__((constructor)) static void begin(void) { original = getpid(); }
static int injecting(const char *mode)
{
    const char *chosen = getenv("XF_TEST_PUBLISH_MODE");
    return getpid() != original && chosen && !strcmp(chosen, mode);
}
static void mark(char value)
{
    const char *path = getenv("XF_TEST_PUBLISH_MARKER");
    int fd = path ? syscall(SYS_openat, AT_FDCWD, path,
                           O_WRONLY | O_CREAT | O_APPEND, 0600) : -1;
    if (fd >= 0) {
        (void)syscall(SYS_write, fd, &value, 1);
        (void)syscall(SYS_close, fd);
    }
}
static int open_identity(int dir, const char *path, int flags, mode_t mode)
{
    if (injecting("identity") && path && !strcmp(path, "identity")) {
        mark('I');
        errno = EACCES;
        return -1;
    }
    return syscall(SYS_openat, dir, path, flags, mode);
}
int openat(int dir, const char *path, int flags, ...)
{
    mode_t mode = 0;
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    return open_identity(dir, path, flags, mode);
}
int openat64(int dir, const char *path, int flags, ...)
{
    mode_t mode = 0;
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    return open_identity(dir, path, flags, mode);
}
int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start)(void *), void *arg)
{
    typedef int (*create_fn)(pthread_t *, const pthread_attr_t *,
                              void *(*)(void *), void *);
    create_fn real_create;
    if (injecting("worker")) {
        mark('W');
        return EAGAIN;
    }
    real_create = (create_fn)dlsym(RTLD_NEXT, "pthread_create");
    return real_create ? real_create(thread, attr, start, arg) : EAGAIN;
}
'''
    library = base / 'fork-policy.so'
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-shared', '-fPIC',
                    '-x', 'c', '-', '-ldl', '-pthread', '-o', str(library)],
                   input=source.encode(), check=True)
    return str(library)


def scenario(git, base):
    origin = base / 'origin.git'
    library = fork_fixture(base)
    envs, roots = {}, {}
    for who in ('A', 'B'):
        home = base / ('home-' + who)
        home.mkdir(mode=0o700)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(('GIT_', 'XFILE_', 'XDG_', 'XF_TEST_PUBLISH_'))
               and k != 'LD_PRELOAD'}
        env.update(HOME=str(home), GIT_CONFIG_NOSYSTEM='1',
                   GIT_CONFIG_GLOBAL=str(home / '.gitconfig'),
                   GIT_TERMINAL_PROMPT='0', XFILE_UNLOCK_BACKEND='file')
        envs[who], roots[who] = env, base / who
    marker = base / 'faults'
    envs['A'].update(LD_PRELOAD=library, XF_TEST_PUBLISH_MARKER=str(marker))

    def run(who, *args, expected=0, timeout=40):
        result = subprocess.run([git, *map(str, args)], env=envs[who], cwd=base,
                                stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
        if expected is not None:
            assert result.returncode == expected, (args, result.returncode, result.stderr)
        return result

    def xf(who, *args, **kwargs):
        return run(who, '-C', roots[who], 'xfile', *args, **kwargs)

    def offers():
        return run('B', '--git-dir', origin, 'for-each-ref', '--format=%(refname)',
                   'refs/xfile/v6/offers').stdout.splitlines()

    def wait(predicate, label):
        deadline = time.monotonic() + 15
        while not predicate():
            assert time.monotonic() < deadline, label
            time.sleep(.1)

    def stop(proc=None):
        xf('A', 'link', '--stop', expected=None, timeout=15)
        if proc is not None:
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)

    run('A', 'init', '--bare', '--quiet', origin)
    for who in envs:
        run(who, 'clone', '--quiet', origin, roots[who])
        run(who, 'config', '--global', 'xfile.stun', 'off')
    directory = roots['A'] / 'xfdoc'
    directory.mkdir()
    content = b'forked publisher fixture\n' * 49153
    (directory / 'assembly.step').write_bytes(content)
    xf('A', 'add', 'xfdoc')
    identity = xf('A', 'id').stdout

    for foreground in (False, True):
        envs['A']['XF_TEST_PUBLISH_MODE'] = 'identity'
        proc = None
        try:
            if foreground:
                logfile = base / 'foreground.log'
                with logfile.open('wb') as record:
                    proc = subprocess.Popen([git, '-C', str(roots['A']), 'xfile', 'link',
                                             '--dir=xfdoc', '--foreground'],
                                            env=envs['A'], cwd=base, stdin=subprocess.DEVNULL,
                                            stdout=record, stderr=record)
                wait(lambda: b'XFile link active' in logfile.read_bytes() or proc.poll() is not None,
                     'foreground startup')
                assert proc.poll() is None, logfile.read_bytes()
            else:
                result = xf('A', 'link', '--dir=xfdoc')
                assert b'Linked ' in result.stdout, result
            # Do not accept the transient ref written before worker startup.
            for unused in range(5):
                time.sleep(.2)
                assert not marker.exists(), 'a forked publisher attempted to unlock the identity again'
                assert len(offers()) == 1, 'publisher withdrew its offer after reporting ready'
            xf('B', 'clone', '--all')
            received = (roots['B'] / 'xfdoc' / 'assembly.step').read_bytes()
            assert hashlib.sha256(received).digest() == hashlib.sha256(content).digest()
            assert xf('A', 'id').stdout == identity
            assert not marker.exists(), 'a forked publisher attempted to unlock the identity again'
        finally:
            stop(proc)
        wait(lambda: not offers(), 'explicit stop should withdraw the offer')
    print('PASS simulated unavailable post-fork identity: foreground/background offers persist, '
          'authorized clone SHA-256 matches and the device identity is unchanged')

    for foreground in (False, True):
        envs['A']['XF_TEST_PUBLISH_MODE'] = 'worker'
        marker.write_bytes(b'')
        args = ['link', '--dir=xfdoc'] + (['--foreground'] if foreground else [])
        started = time.monotonic()
        try:
            result = xf('A', *args, expected=7, timeout=15)
            assert time.monotonic() - started < 15
            output = result.stdout + result.stderr
            assert b'Linked ' not in output and b'XFile link active' not in output, output
            assert marker.read_bytes() == b'W', 'worker fault was not injected exactly once'
            assert not offers(), 'failed startup left an offer'
        finally:
            stop()
        # A failed attempt must release both the checkout and device/project locks.
        envs['A']['XF_TEST_PUBLISH_MODE'] = 'identity'
        marker.unlink()
        try:
            xf('A', 'link', '--dir=xfdoc')
            xf('B', 'clone', '--all')
            assert xf('A', 'id').stdout == identity
        finally:
            stop()
        assert not offers()
    print('PASS worker startup failure is bounded, never reports ready, withdraws its offer '
          'and permits a successful retry without replacing device credentials')


if __name__ == '__main__':
    if not sys.platform.startswith('linux'):
        print('SKIP publisher startup fault injection requires Linux LD_PRELOAD; '
              'macOS native Keychain needs its separate device acceptance')
    else:
        with tempfile.TemporaryDirectory(prefix='xf-publisher-start-') as work:
            scenario(str(Path(sys.argv[1]).resolve()), Path(work).resolve())
