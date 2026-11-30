"""Stock `git blame` vs. the --threads patch (results/git-threads/), interleaved.

Before timing, every configuration's output is compared byte-for-byte with
stock git; any difference aborts. Reports medians and the patched build's
prefetch counters (GIT_TRACE_BLAME_PREFETCH).

    python3 -m bench.git_blame_threads WORKLOADS.json STOCK_GIT PATCHED_GIT OUT.json \
        [--threads 1,2,4,8] [--repeats 7] [--format --porcelain]
"""
import argparse
import json
import random
import re
import statistics
import subprocess
import time
from src.history import git_environment

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('workloads')
    parser.add_argument('stock_git')
    parser.add_argument('patched_git')
    parser.add_argument('output')
    parser.add_argument('--threads', default='1,2,4,8')
    parser.add_argument('--repeats', type=int, default=7)
    parser.add_argument('--format', default='--porcelain')
    parser.add_argument('--extra', default='', help='extra blame options, space separated')
    args = parser.parse_args()
    env = git_environment()
    configs = [('stock', None)] + [('patched', int(t)) for t in args.threads.split(',')]
    results = []
    for w in json.load(open(args.workloads)):
        def cmd(kind, threads):
            binary = args.stock_git if kind == 'stock' else args.patched_git
            extra = args.extra.split() + ([f'--threads={threads}'] if threads is not None else [])
            return [binary, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame',
                    args.format, *extra, w['revision'], '--', w['path']]
        expected = subprocess.run(cmd('stock', None), capture_output=True, env=env, check=True).stdout
        counters = {}
        for kind, threads in configs[1:]:
            proc = subprocess.run(cmd(kind, threads), capture_output=True, check=True,
                                  env=dict(env, GIT_TRACE_BLAME_PREFETCH='1'))
            if proc.stdout != expected:
                raise SystemExit(f"OUTPUT MISMATCH: {w['name']} threads={threads}")
            m = re.search(rb'submitted (\d+) hit (\d+) waited (\d+) stolen (\d+) missed (\d+)', proc.stderr)
            counters[threads] = dict(zip(('submitted', 'hit', 'waited', 'stolen', 'missed'),
                                         map(int, m.groups()))) if m else None
        walls = {c: [] for c in configs}
        for i in range(args.repeats):
            for c in random.Random(i).sample(configs, len(configs)):
                start = time.perf_counter()
                subprocess.run(cmd(*c), stdout=subprocess.DEVNULL, env=env, check=True)
                walls[c].append(time.perf_counter() - start)
        stock = statistics.median(walls[('stock', None)])
        for (kind, threads), values in walls.items():
            median = statistics.median(values)
            row = dict(workload=w['name'], build=kind, threads=threads, runs=len(values),
                       median_ms=median * 1e3, min_ms=min(values) * 1e3,
                       speedup_vs_stock=stock / median, counters=counters.get(threads))
            results.append(row)
            label = 'stock' if threads is None else f'threads={threads}'
            extra = '' if not row['counters'] else ' ' + ' '.join(f'{k} {v}' for k, v in row['counters'].items())
            print(f"{w['name']:22} {label:10} median {median*1e3:8.1f} ms  min {min(values)*1e3:8.1f} ms  "
                  f"{stock/median:5.2f}x{extra}", flush=True)
    json.dump(results, open(args.output, 'w'), indent=2)

if __name__ == '__main__':
    main()
