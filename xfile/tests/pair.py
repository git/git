# SPDX-License-Identifier: GPL-2.0-only
"""Exercise first use in two controlling terminals with no imported profile."""

import contextlib
import os
import pty
import re
import select
import signal
import sys
import time


@contextlib.contextmanager
def terminal(home, *args):
    pid, fd = pty.fork()
    if not pid:
        os.environ["HOME"] = os.path.abspath(home)
        os.environ["GIT_TERMINAL_PROMPT"] = "1"
        os.chdir(os.path.join(home, "project"))
        os.execvp("git", ["git", "xfile", *args])
    try:
        yield fd
        if home == "receiver":
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                child, status = os.waitpid(pid, os.WNOHANG)
                if child:
                    pid = None
                    if status:
                        raise RuntimeError("receiver failed: %d" % status)
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("receiver did not finish")
    finally:
        os.close(fd)
        if pid is not None:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            os.waitpid(pid, 0)


def expect(fd, prompt):
    deadline = time.monotonic() + 30
    data = b""
    while prompt not in data:
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not select.select([fd], [], [], remaining)[0]:
            raise RuntimeError("timed out waiting for %r" % prompt)
        chunk = os.read(fd, 4096)
        if not chunk:
            raise RuntimeError("EOF waiting for %r" % prompt)
        data += chunk
    return data


def fingerprint(fd):
    message = expect(fd, b"Type yes to pair")
    return re.search(rb"Verification fingerprint: ([^\r\n]+)", message)[1]


# Keep discovery local. Only run when the caller permits the default
# invitation and data listeners on this host.
os.environ["XFILE_INVITE_INTERFACE"] = "none"
os.environ.pop("XFILE_INVITE_LOCAL_PORT", None)
mode = sys.argv[1]
if mode == "code":
    args = ["invite", "--dir=docs", "--code"]
else:
    args = ["link"]
    if mode == "file":
        args.append("--file=model.step")

with terminal("publisher", *args) as source:
    if mode == "code":
        preview = expect(source, b"Valid for five minutes")
        code = re.search(rb"Invitation code: ([0-9a-f]{32})", preview)[1]
        port = re.search(rb"Invitation TCP port (\d+)", preview)[1].decode()
        clone = ["clone", "--code", "--connect=tcp:127.0.0.1:" + port]
    else:
        preview = expect(source, b"open for comparison.")
        clone = ["clone"]
    if b"private" in preview or (b"model.step" in preview) != (mode == "file"):
        raise RuntimeError("incorrect publication scope")
    with terminal("receiver", *clone) as target:
        if mode == "code":
            expect(target, b"Enter to cancel")
            os.write(target, code + b"\n")
        else:
            expect(target, b"Select invitation number")
            os.write(target, b"1\n")
            if fingerprint(target) != fingerprint(source):
                raise RuntimeError("different fingerprints")
            for fd in (source, target):
                os.write(fd, b"yes\n")
        selection = expect(target, b"Select item number")
        if mode == "code" and code in selection:
            raise RuntimeError("invitation code echoed by the terminal")
        os.write(target, b"all\n" if mode == "all" else b"1\n")
        expect(target, b"[y/N]")
        os.write(target, b"y\n")
    if mode == "all":
        reports = expect(source, b"extra  100%  Confirmed: ready in worktree")
        peer = re.search(rb"Paired with (\S+)\. Sharing", reports)[1]
        for path in (b"docs", b"extra"):
            label = b"[" + peer + b"] " + path
            if reports.count(label + b"  100%  Confirmed: ready in worktree") != 1:
                raise RuntimeError("missing or duplicate receipt for %r" % label)
