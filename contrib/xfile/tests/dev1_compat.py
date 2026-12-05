#!/usr/bin/env python3
"""Run the same real repositories under a 1.4-dev.1 binary and the candidate in both directions.
Two locally supplied executable paths are required; the test performs no downloads.
"""
import argparse
import hashlib
import os
from pathlib import Path
import shlex
import sys
import tempfile
from e2e import check, digest, evidence, suite


def interop(new, old, owner_is_old):
    with tempfile.TemporaryDirectory(prefix="xfile-interop-") as tmp:
        root = Path(tmp)
        wrapper = root / "git"
        old_name = "A" if owner_is_old else "B"
        wrapper.write_text("#!/bin/sh\ncase \"$XFILE_HOME\" in */state-"+old_name+") exec "+
                           shlex.quote(str(old))+" \"$@\" ;; *) exec "+shlex.quote(str(new))+" \"$@\" ;; esac\n")
        wrapper.chmod(0o700)
        def transfer(git, base, roots, envs, keys, endpoints, workspace, device, server):
            data = roots["A"] / "compatible-model.step"
            data.write_bytes(os.urandom(5*1024*1024))
            expected = digest(data)
            device("A","xfile","add","--to=B","--",data.name)
            device("B","xfile","clone","--host=A","--file="+data.name)
            check(digest(roots["B"]/data.name)==expected,"compatible transfer mismatch")
            check(device("A","xfile","--version").strip()!=device("B","xfile","--version").strip(),"two builds required")
            evidence("cross-release-transfer", publisher=device("A","xfile","--version").strip(),
                     receiver=device("B","xfile","--version").strip(), bytes=data.stat().st_size, sha256=expected)
        suite(str(wrapper),root,extra=transfer)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate",type=Path)
    parser.add_argument("previous",type=Path)
    args=parser.parse_args()
    for mode in (True,False):
        interop(args.candidate.resolve(),args.previous.resolve(),mode)
