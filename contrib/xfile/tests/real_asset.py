#!/usr/bin/env python3
"""Read a specified original once into a new private fixture, then exercise paired exchange.
Writes solely to temporary isolated repositories. The published path and command
output inside the fixture are synthetic. Prints hashes and sizes, never CAD contents.
"""
import argparse
import hashlib
import os
from pathlib import Path
import stat
import tempfile
import time

from e2e import check, digest, evidence, suite


def stage_source(source, destination):
    fd = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as inp:
        before = os.fstat(fd)
        check(stat.S_ISREG(before.st_mode), "source must be a regular file")
        sha = hashlib.sha256()
        blob = hashlib.sha1()
        blob.update(f"blob {before.st_size}\0".encode("ascii"))
        count = 0
        with destination.open("xb") as out:
            while chunk := inp.read(1024 * 1024):
                out.write(chunk)
                sha.update(chunk)
                blob.update(chunk)
                count += len(chunk)
        after = os.fstat(fd)
        check(count == before.st_size == after.st_size and before.st_mtime_ns == after.st_mtime_ns
              and before.st_ctime_ns == after.st_ctime_ns, "source changed during copy")
    return count, sha.hexdigest(), blob.hexdigest()


def run(git, source, expected, scratch, unix):
    with tempfile.TemporaryDirectory(prefix="xf-private-cad-", dir=scratch) as temp:
        base = Path(temp).resolve()
        def workflow(exe, fixture, roots, envs, keys, endpoints, workspace, device, server):
            name = "isolated-acceptance.step"
            size, sha, blob = stage_source(source, roots["A"] / name)
            check(blob == expected, "source Git blob does not match the independently supplied ID")
            device("A", "xfile", "add", "--to=B", "--", name)
            start = time.monotonic()
            device("B", "xfile", "clone", "--host=A", "--file=" + name)
            elapsed = time.monotonic() - start
            check(digest(roots["B"] / name) == sha, "restored file SHA-256 mismatch")
            device("C", "xfile", "clone", "--host=A", "--file=" + name, code=5)
            check(not (roots["C"] / name).exists(), "unauthorized checkout acquired private asset")
            evidence("specified-original", bytes=size, git_blob_sha1=blob, sha256=sha,
                     restored_sha256=sha, transfer_seconds=round(elapsed, 3),
                     transport="same-host-unix" if unix else "same-host-loopback",
                     candidate_sha256=digest(Path(exe)))
        suite(str(git.resolve()), base, unix=unix, extra=workflow)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("git", type=Path)
    parser.add_argument("source", type=Path)
    parser.add_argument("--expected-blob", required=True)
    parser.add_argument("--scratch", type=Path)
    parser.add_argument("--unix", action="store_true")
    args = parser.parse_args()
    if not args.source.is_file() or args.source.is_symlink():
        parser.error("original file is unavailable; use a readable regular file")
    run(args.git, args.source, args.expected_blob.lower(), args.scratch, args.unix)
