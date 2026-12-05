#!/usr/bin/env python3
"""Linux test-only repeated native TCP-loopback transfer of 53 distinct 4 MiB blocks.

A single owner publication is fixed. Empty the receiving XFile entry, binary
cache and working copy between fetches. Report each recipient child process's
RSS with wait4. The OS page cache remains warm. Run: bench212.py /path/to/git.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

from e2e import check, digest, evidence, suite, write_large


def bench(n):
    def run(git, base, roots, envs, keys, endpoints, workspace, device, server):
        name = "xfile-bench-212.step"
        a, b = roots['A'] / name, roots['B'] / name
        sha = write_large(a)
        start = time.monotonic()
        device('A', 'xfile', 'add', '--to=B', '--', name)
        evidence('bench-publish', sha256=sha, seconds=round(time.monotonic() - start, 3))
        times, rss = [], []
        for sample in range(1, n + 1):
            check(not b.exists(), 'receiver file must be absent')
            check(name not in {e['path'] for e in json.loads(device('B', 'xfile', 'list', '--json'))},
                  'receiver cache entry must be absent')
            with tempfile.TemporaryFile() as err:
                start = time.monotonic()
                p = subprocess.Popen([git, '-C', str(roots['B']), 'xfile', 'clone', '--host=A',
                                      '--file=' + name], env=envs['B'], stdout=err, stderr=err)
                _, status, usage = os.wait4(p.pid, 0)
                elapsed = time.monotonic() - start
                p.returncode = os.waitstatus_to_exitcode(status)
                err.seek(0)
                check(p.returncode == 0, 'fetch failed: ' + err.read().decode(errors='replace'))
            check(digest(b) == sha, 'restored SHA-256 mismatch')
            rss.append(usage.ru_maxrss / 1024)
            times.append(elapsed)
            evidence('bench-sample', n=sample, seconds=round(elapsed, 3), receiver_rss_mib=round(rss[-1], 3))
            device('B', 'xfile', 'del', '--', name)
            b.unlink()
        device('A', 'xfile', 'del', '--', name)
        evidence('bench-summary', samples=n, path='IPv4-loopback', real_lan=False,
                 source='synthetic', os_page_cache='not evicted', receiver_xfile_cache='cold',
                 executable_sha256=digest(Path(git)), median_seconds=round(statistics.median(times),3),
                 nearest_rank_p95_seconds=round(sorted(times)[math.ceil(.95*n)-1],3),
                 max_receiver_rss_mib=round(max(rss),3))
    return run


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('git', type=Path)
    parser.add_argument('--samples', type=int, default=30)
    parser.add_argument('--scratch', type=Path)
    args = parser.parse_args()
    if args.samples < 1 or args.samples > 100:
        parser.error('samples must be between 1 and 100')
    with tempfile.TemporaryDirectory(prefix='xf-bench-', dir=args.scratch) as d:
        suite(str(args.git.resolve()), Path(d).resolve(), extra=bench(args.samples))
