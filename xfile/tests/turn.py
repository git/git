# SPDX-License-Identifier: GPL-2.0-only
"""A local RFC 6062 active-connection fixture. Only dial the test publisher."""

import hashlib
import hmac
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import time

home = Path("beta").resolve()
env = dict(os.environ, HOME=str(home), GIT_CONFIG_GLOBAL=str(home / ".gitconfig"))
git = ["git", "-C", "beta/project", "xfile"]
key = hashlib.sha256(b"user:example:fixture").digest()
cookie = bytes.fromhex("2112a442")
port = int(sys.argv[1])
slow = "--slow" in sys.argv
refreshes = []


def attribute(kind, value):
    return struct.pack("!HH", kind, len(value)) + value + bytes(-len(value) % 4)


nonce = b"obMatJos2wAAAfixture"
fresh = b"obMatJos2wAAArenewed"


def authentication(token):
    return (attribute(30, hashlib.sha256(b"user:example").digest()) +
            attribute(20, b"example") + attribute(21, token) +
            attribute(0x8002, bytes.fromhex("00020000")) +
            attribute(29, bytes.fromhex("00020000")))


def mac(data):
    return attribute(28, hmac.new(key, data, "sha256").digest())


def read(sock, size):
    data = b""
    while len(data) < size:
        part = sock.recv(size - len(data))
        assert part
        data += part
    return data


def exchange(sock, method, attrs, reply, mode="ok", token=nonce):
    kind, length, tx = struct.unpack("!HH16s", read(sock, 20))
    assert kind == method and tx[:4] == cookie
    msg = read(sock, length)
    if mode == "challenge":
        assert msg == attrs
        sock.sendall(struct.pack("!HH16s", 0x110 | method, len(reply), tx) + reply)
        return
    auth = authentication(token)
    prefix = struct.pack("!HH16s", method, length, tx) + attrs + auth
    assert msg == attrs + auth + mac(prefix)
    if mode.startswith("stale"):
        replacement = {"stale-repeat": token, "stale-privacy": b"obMatJos2gAAAfresh"}
        reply = (attribute(9, bytes([0, 0, 4, 38])) +
                 attribute(20, b"wrong" if mode == "stale-realm" else b"example") +
                 attribute(21, replacement.get(mode, fresh)) +
                 attribute(0x8002, bytes.fromhex("00020000")))
        signed = mode == "stale-bad-tag"
        data = struct.pack("!HH16s", 0x110 | method, len(reply) + 36 * signed, tx) + reply
        if signed:
            data += bytes.fromhex("001c0020") + bytes(32)
        sock.sendall(data)
        return tx
    if mode == "wrong-id":
        tx = bytes(16)
    data = struct.pack("!HH16s", 0x100 | method, len(reply) + 36, tx) + reply
    tag = mac(data)
    if mode == "bad-tag":
        tag = tag[:-1] + bytes([tag[-1] ^ 1])
    sock.sendall(data + tag)
    return tx


def serve(control, mode, count):
    control.settimeout(6)
    alloc = attribute(25, bytes([6, 0, 0, 0]))
    challenge = (attribute(9, bytes([0, 0, 4, 1])) + attribute(20, b"example") +
                 attribute(21, nonce) + attribute(0x8002, bytes.fromhex("00020000")))
    exchange(control, 3, alloc, challenge, "challenge")
    addr = struct.pack("!HHI", 1, port ^ 0x2112, 0x7f000001 ^ 0x2112a442)
    token = nonce
    if mode == "recover" and count == 1:
        old = exchange(control, 3, alloc, b"", "stale")
        token = fresh
    reply = attribute(22, addr) + attribute(13, struct.pack("!I", 60))
    tx = exchange(control, 3, alloc, reply, mode, token)
    if token == fresh:
        assert tx != old
    if mode in ("wrong-id", "bad-tag") or mode.startswith("stale"):
        # Early header rejection may reset a stream with unread bytes.
        try:
            assert control.recv(1) == b""
        except ConnectionResetError:
            pass
        return
    connection = attribute(42, b"test")
    exchange(control, 10, attribute(18, addr), connection, token=token)
    with listener.accept()[0] as data, socket.create_connection(("127.0.0.1", port), 6) as peer:
        data.settimeout(6)
        exchange(data, 11, connection, b"", token=token)
        forwarded = 0
        while True:
            ready = select.select([data, peer, control], [], [], 8)[0]
            assert ready
            for src in ready:
                if src == control:
                    if not control.recv(1, socket.MSG_PEEK):
                        return
                    if token == nonce:
                        exchange(control, 4, b"", b"", "stale")
                        token = fresh
                    exchange(control, 4, b"", attribute(13, struct.pack("!I", 60)), token=token)
                    refreshes.append(time.monotonic())
                    continue
                buf = src.recv(4096)
                if not buf:
                    return
                if src == peer:
                    forwarded += len(buf)
                    if count >= 2 and forwarded > 256:
                        if mode == "drop" or (mode == "recover" and count == 2):
                            return
                        if mode == "corrupt":
                            buf = buf[:-1] + bytes([buf[-1] ^ 1])
                            mode = "tampered"
                if slow and mode == "recover" and src == peer:
                    # Drain 1 MiB in 36s, crossing the 30s refresh point
                    # without stalling an individual data frame.
                    time.sleep(36 * len(buf) / 1048576)
                (peer if src == data else data).sendall(buf)


def run(mode):
    args = ["clone", "--host=alpha", "--file=turn.step"]
    if mode == "timeout":
        args.append("--timeout=2")
    proc = subprocess.Popen(git + args, env=env, stderr=subprocess.PIPE)
    try:
        count = 0
        deadline = time.monotonic() + (90 if slow else 30)
        while proc.poll() is None:
            assert time.monotonic() < deadline
            if not select.select([listener], [], [], 0.1)[0]:
                assert count or proc.poll() is None, "client exited before connecting"
                continue
            with listener.accept()[0] as control:
                count += 1
                if mode in ("timeout", "cancel"):
                    control.settimeout(6)
                    read(control, 28)
                    if mode == "cancel":
                        proc.send_signal(signal.SIGINT)
                    assert control.recv(1) == b""
                else:
                    try:
                        serve(control, mode, count)
                    except (ConnectionResetError, BrokenPipeError):
                        if mode != "corrupt":
                            raise
            if mode not in ("recover", "drop", "corrupt"):
                break
        err = proc.communicate(timeout=8)[1]
        success = mode == "recover"
        expected = {"recover": 3, "drop": 3, "corrupt": 2}
        assert count == expected.get(mode, 1), (mode, count, err)
        assert (proc.returncode == 0) == success, (mode, err)
        assert b"fixture" not in err
        if mode == "corrupt":
            assert proc.returncode == 6
        if mode == "timeout":
            assert b"timed out" in err
        if mode == "cancel":
            assert proc.returncode == -signal.SIGINT
        assert (home / "project/turn.step").exists() == success
        assert not (home / "project/.git/index.lock").exists()
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()


with socket.socket() as listener:
    listener.settimeout(6)
    listener.bind(("127.0.0.1", 0))
    listener.listen(4)
    endpoint = "127.0.0.1:%d" % listener.getsockname()[1]
    subprocess.check_call(git + ["config", "turn", endpoint], env=env)
    credentials = home / ".local/state/git-xfile/turn"
    try:
        credentials.write_text(endpoint + "\nexample\nuser\nfixture\n")
        credentials.chmod(0o644)
        result = subprocess.run(git + ["list", "--available"], env=env, timeout=6)
        assert result.returncode and not select.select([listener], [], [], 0)[0]
        credentials.chmod(0o600)
        for case in ("wrong-id", "bad-tag", "stale-realm", "stale-repeat",
                     "stale-privacy", "stale-bad-tag", "timeout", "cancel",
                     "corrupt", "drop", "recover"):
            run(case)
        if slow:
            assert refreshes
    finally:
        credentials.unlink()
        subprocess.check_call(git + ["config", "turn", "off"], env=env)
