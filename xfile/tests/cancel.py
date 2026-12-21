# SPDX-License-Identifier: GPL-2.0-only
"""Send signals only after the isolated transport helper has started."""

import os
from pathlib import Path
import signal
import subprocess
import time

root = Path.cwd()
marker = root / "helper.pid"
env = dict(os.environ, HOME=str(root / "cancel-home"), TEST_PID=str(marker),
           GIT_SSH=str(root / "mock-ssh"), GIT_SSH_VARIANT="ssh")
env.pop("GIT_SSH_COMMAND", None)
Path(env["HOME"]).mkdir(mode=0o700)


def check(sig, ignored, blocked=()):
    args = ["git", "-C", "cancel", "-c", "xfile.linkBackend=git",
            "xfile", "clone", "--all", "--timeout=3"]
    old = signal.signal(signal.SIGINT, signal.SIG_IGN if ignored else signal.SIG_DFL)
    if blocked:
        mask = signal.pthread_sigmask(signal.SIG_BLOCK, blocked)
    try:
        proc = subprocess.Popen(args, stderr=subprocess.PIPE, env=env)
    finally:
        if blocked:
            signal.pthread_sigmask(signal.SIG_SETMASK, mask)
        signal.signal(signal.SIGINT, old)
    try:
        until = time.monotonic() + 8
        while not marker.exists() or not marker.read_text().strip():
            assert proc.poll() is None and time.monotonic() < until
            time.sleep(0.01)
        helper = int(marker.read_text())
        if sig:
            proc.send_signal(sig)
        err = proc.communicate(timeout=8)[1]
        assert proc.returncode == -(sig or signal.SIGTERM), (sig, err)
        if not sig:
            assert b"timed out" in err
        assert not (root / "cancel/.git/index.lock").exists()
        for _ in range(100):
            try:
                os.kill(helper, 0)
            except ProcessLookupError:
                break
            time.sleep(0.02)
        else:
            raise AssertionError("transport helper survived cancellation")
        marker.unlink()
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()


check(signal.SIGINT, False)
check(signal.SIGINT, True)
check(signal.SIGTERM, False)
check(None, False)
if hasattr(signal, "pthread_sigmask"):
    check(signal.SIGINT, False, [signal.SIGINT])
    check(None, False, [signal.SIGALRM, signal.SIGTERM])
