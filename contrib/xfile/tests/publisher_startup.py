"""Linux publisher startup faults; optional second argument selects one case.

The unavailable SO_ACCEPTCONN case models the macOS syscall result, not a
macOS Keychain or native operating-system acceptance test.
"""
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
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
static pid_t original;
static atomic_uint interrupted_reads;
static atomic_uint interrupted_listens;
static void after_fork(void)
{
    atomic_store(&interrupted_reads, 0);
    atomic_store(&interrupted_listens, 0);
}
__attribute__((constructor)) static void begin(void)
{
    original = getpid();
    pthread_atfork(NULL, NULL, after_fork);
}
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
static ssize_t read_at(int fd, void *buf, size_t count, off64_t offset)
{
    unsigned bit = count == 1 ? 1 : count == 8 ? 2 : 0;
    if (injecting("eintr") && bit &&
        !(atomic_fetch_or(&interrupted_reads, bit) & bit)) {
        mark(bit == 1 ? 'S' : 'L');
        errno = EINTR;
        return -1;
    }
    return syscall(SYS_pread64, fd, buf, count, offset);
}
ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    return read_at(fd, buf, count, offset);
}
ssize_t pread64(int fd, void *buf, size_t count, off64_t offset)
{
    return read_at(fd, buf, count, offset);
}
int poll(struct pollfd *fds, nfds_t count, int timeout)
{
    typedef int (*poll_fn)(struct pollfd *, nfds_t, int);
    poll_fn real_poll = (poll_fn)dlsym(RTLD_NEXT, "poll");
    const char *mode = getenv("XF_TEST_PUBLISH_MODE");
    int rc;
    if (!real_poll) {
        errno = ENOSYS;
        return -1;
    }
    rc = real_poll(fds, count, timeout);
    /* Exercise a pipe boundary condition, not a claim about macOS poll.
     * The foreground supervisor is the original process, so this mode
     * must also apply without fork. Sockets and empty life pipes stay intact. */
    if (rc > 0 && mode && !strcmp(mode, "ready-hup")) {
        for (nfds_t i = 0; i < count; i++) {
            struct stat st;
            int available;
            if (fds[i].fd >= 0 && (fds[i].revents & POLLIN) &&
                !fstat(fds[i].fd, &st) && S_ISFIFO(st.st_mode) &&
                !ioctl(fds[i].fd, FIONREAD, &available) && available > 0) {
                fds[i].revents = POLLHUP;
                mark('H');
            }
        }
    }
    return rc;
}
int getsockopt(int fd, int level, int option, void *value, socklen_t *length)
{
    typedef int (*option_fn)(int, int, int, void *, socklen_t *);
    option_fn real_option;
    if (injecting("acceptconn-unsupported") && level == SOL_SOCKET && option == SO_ACCEPTCONN) {
        mark('U');
        errno = ENOPROTOOPT;
        return -1;
    }
    real_option = (option_fn)dlsym(RTLD_NEXT, "getsockopt");
    if (real_option)
        return real_option(fd, level, option, value, length);
    errno = ENOSYS;
    return -1;
}
int listen(int fd, int backlog)
{
    typedef int (*listen_fn)(int, int);
    listen_fn real_listen = (listen_fn)dlsym(RTLD_NEXT, "listen");
    int rc;
    if (!real_listen) {
        errno = ENOSYS;
        return -1;
    }
    if (injecting("listener")) {
        mark('N');
        errno = ENOTSOCK;
        return -1;
    }
    if (injecting("listener-denied")) {
        mark('P');
        errno = EPERM;
        return -1;
    }
    if (injecting("listener-datagram")) {
        /* Replace the inherited listener with a real UDP descriptor. The
         * production check must reject the actual kernel listen failure. */
        int datagram = socket(AF_INET, SOCK_DGRAM, 0);
        if (datagram < 0 || dup2(datagram, fd) < 0)
            _exit(71);
        if (datagram != fd)
            close(datagram);
        mark('D');
    }
    if (injecting("listen-eintr") && !atomic_exchange(&interrupted_listens, 1)) {
        mark('E');
        errno = EINTR;
        return -1;
    }
    rc = real_listen(fd, backlog);
    if (!rc && (injecting("acceptconn-unsupported") || injecting("listen-eintr")))
        mark('V');
    return rc;
}
int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start)(void *), void *arg)
{
    typedef int (*create_fn)(pthread_t *, const pthread_attr_t *,
                              void *(*)(void *), void *);
    create_fn real_create;
    if (injecting("worker-signal")) {
        mark('K');
        kill(getpid(), SIGKILL);
        _exit(70);
    }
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


def scenario(git, base, only=None):
    successes = (
        'identity', 'eintr', 'ready-hup', 'acceptconn-unsupported', 'listen-eintr',
    )
    failures = (
        ('worker', b'W', b'unable to start XFile data worker watchdog'),
        ('worker-signal', b'K', b'data worker terminated by signal 9'),
        ('listener', b'N', b'cannot listen on XFile data socket'),
        ('listener-denied', b'P', b'cannot listen on XFile data socket'),
        ('listener-datagram', b'D', b'cannot listen on XFile data socket'),
    )
    if only is not None and only not in successes + tuple(item[0] for item in failures):
        raise ValueError('unknown publisher startup case: ' + only)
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
            assert result.returncode == expected, (
                envs[who].get('XF_TEST_PUBLISH_MODE'), args, result.returncode, result.stderr)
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

    for mode in successes:
        if only is not None and mode != only:
            continue
        for foreground in (False, True):
            envs['A']['XF_TEST_PUBLISH_MODE'] = mode
            marker.write_bytes(b'')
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
                    assert len(offers()) == 1, 'publisher withdrew its offer after reporting ready'
                xf('B', 'clone', '--all')
                received = (roots['B'] / 'xfdoc' / 'assembly.step').read_bytes()
                assert hashlib.sha256(received).digest() == hashlib.sha256(content).digest()
                assert xf('A', 'id').stdout == identity
                if mode == 'identity':
                    assert not marker.read_bytes(), 'a forked publisher attempted to unlock the identity again'
                elif mode == 'eintr':
                    assert set(marker.read_bytes()) == set(b'SL'), (
                        'both state and lease reads must encounter EINTR', marker.read_bytes())
                elif mode == 'ready-hup':
                    assert set(marker.read_bytes()) == set(b'H'), (
                        'ready pipe must report HUP with unread buffered data', marker.read_bytes())
                elif mode == 'acceptconn-unsupported':
                    assert marker.read_bytes() == b'V', (
                        'listener must be confirmed without querying SO_ACCEPTCONN', marker.read_bytes())
                else:
                    assert marker.read_bytes() == b'EV', (
                        'interrupted listen must retry and reach the real kernel', marker.read_bytes())
            finally:
                stop(proc)
            wait(lambda: not offers(), 'explicit stop should withdraw the offer')
        print('PASS publisher startup ' + mode + ': foreground/background offers persist, '
              'authorized clone SHA-256 matches, identity is stable and stop withdraws the offer',
              flush=True)

    for mode, fault, diagnostic in failures:
        if only is not None and mode != only:
            continue
        for foreground in (False, True):
            envs['A']['XF_TEST_PUBLISH_MODE'] = mode
            marker.write_bytes(b'')
            args = ['link', '--dir=xfdoc'] + (['--foreground'] if foreground else [])
            started = time.monotonic()
            try:
                result = xf('A', *args, expected=7, timeout=15)
                assert time.monotonic() - started < 15
                output = result.stdout + result.stderr
                assert b'Linked ' not in output and b'XFile link active' not in output, output
                assert diagnostic in result.stderr, (mode, foreground, result.stderr)
                assert marker.read_bytes() == fault, (
                    'worker fault was not injected exactly once', mode, marker.read_bytes())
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
                assert not marker.exists(), 'retry attempted a post-fork identity read'
            finally:
                stop()
            assert not offers()
        print('PASS publisher startup ' + mode + ': foreground/background failure is diagnosed, '
              'no false readiness or retained offer, retry succeeds with the original identity',
              flush=True)


if __name__ == '__main__':
    if not sys.platform.startswith('linux'):
        print('SKIP publisher startup fault injection requires Linux LD_PRELOAD; '
              'macOS native Keychain needs its separate device acceptance')
    else:
        with tempfile.TemporaryDirectory(prefix='xf-publisher-start-') as work:
            scenario(str(Path(sys.argv[1]).resolve()), Path(work).resolve(),
                     sys.argv[2] if len(sys.argv) > 2 else None)
