"""Stock `git blame` vs. the --threads patch (results/git-threads/), interleaved.

Before timing, every configuration's output is compared byte-for-byte with
stock git; any difference aborts. Reports median wall time (and every run's time, walls_ms), median CPU time
(user + system over all threads, cpu_ms), peak resident memory (ru_maxrss of
the git process) and the patched build's prefetch counters
(GIT_TRACE_BLAME_PREFETCH).

    python3 -m bench.git_blame_threads WORKLOADS.json STOCK_GIT PATCHED_GIT OUT.json \
        [--threads 1,2,4,8] [--depths default] [--repeats 7] [--budget SECONDS]
        [--label STATE] [--format --porcelain]

--depths sweeps the lookahead depth (GIT_TEST_BLAME_LOOKAHEAD): a comma list of
integers and "default" (the patch's own choice: 256 with changed-path Bloom
filters, 16 without). Every thread count above 1 is run at every depth, so
--threads 2,4,8 --depths 8,16,64,256 is a depth x threads grid. --threads=1 is
the stock code path with no lookahead, so it is run once, without a depth.
A thread count written T:W runs --threads=T with GIT_TEST_BLAME_WORKERS=W
(e.g. 2:1, a single worker, which --threads alone cannot request); rows
record threads and workers separately (workers 0 for the stock code path).
Rows record the requested depth (null for default) and, in the counters, the
depth the patch actually used.

With --budget, a workload whose stock blame is slow gets fewer repeats (at
least --min-repeats) so that each configuration takes about that many seconds.
"""
import argparse
import json
import os
import random
import re
import statistics
import subprocess
import sys
import time
from src.history import git_environment

RSS_UNIT = 1 if sys.platform == 'darwin' else 1024  # ru_maxrss: bytes on macOS, KiB on Linux

def run_measured(cmd, env):
    """Run cmd with stdout discarded; return (wall s, peak RSS bytes, CPU s)."""
    start = time.perf_counter()
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, env=env)
    _, status, usage = os.wait4(proc.pid, 0)
    wall = time.perf_counter() - start
    proc.returncode = os.waitstatus_to_exitcode(status)
    if proc.returncode:
        raise subprocess.CalledProcessError(proc.returncode, cmd)
    return wall, usage.ru_maxrss * RSS_UNIT, usage.ru_utime + usage.ru_stime

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('workloads')
    parser.add_argument('stock_git')
    parser.add_argument('patched_git')
    parser.add_argument('output')
    parser.add_argument('--threads', default='1,2,4,8')
    parser.add_argument('--depths', default='default')
    parser.add_argument('--repeats', type=int, default=7)
    parser.add_argument('--budget', type=float, default=None)
    parser.add_argument('--min-repeats', type=int, default=3)
    parser.add_argument('--label', default=None, help='recorded as "state", e.g. the commit-graph state')
    parser.add_argument('--format', default='--porcelain')
    parser.add_argument('--extra', default='', help='extra blame options, space separated')
    args = parser.parse_args()
    env = git_environment()
    depths = [None if d == 'default' else int(d) for d in args.depths.split(',')]
    if any(d is not None and d < 1 for d in depths):
        raise SystemExit('--depths: depths must be at least 1')
    # A config is (build, threads, depth, workers); depth None means the
    # patch's default, workers None means the patch's own (= threads).
    configs = [('stock', None, None, None)]
    for spec in args.threads.split(','):
        t, _, wk = spec.partition(':')
        t, wk = int(t), (int(wk) if wk else None)
        configs += [('patched', t, None, wk)] if t == 1 else [('patched', t, d, wk) for d in depths]

    def config_env(c, **extra):
        _, _, depth, workers = c
        return dict(env, **extra, **({} if depth is None else {'GIT_TEST_BLAME_LOOKAHEAD': str(depth)}),
                    **({} if workers is None else {'GIT_TEST_BLAME_WORKERS': str(workers)}))

    def config_label(threads, depth, workers=None):
        if threads is None:
            return 'stock'
        return (f'threads={threads}' + ('' if workers is None else f':{workers}')
                + ('' if depth is None or threads == 1 else f' depth={depth}'))
    results = []
    for w in json.load(open(args.workloads)):
        def cmd(kind, threads, depth=None, workers=None):
            binary = args.stock_git if kind == 'stock' else args.patched_git
            extra = args.extra.split() + ([f'--threads={threads}'] if threads is not None else [])
            return [binary, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame',
                    args.format, *extra, w['revision'], '--', w['path']]
        start = time.perf_counter()
        expected = subprocess.run(cmd('stock', None), capture_output=True, env=env, check=True).stdout
        stock_estimate = time.perf_counter() - start
        repeats = args.repeats
        if args.budget:
            repeats = max(args.min_repeats, min(args.repeats, int(args.budget / max(stock_estimate, 1e-3))))
        counters = {}
        for c in configs[1:]:
            proc = subprocess.run(cmd(*c), capture_output=True, check=True,
                                  env=config_env(c, GIT_TRACE_BLAME_PREFETCH='1'))
            if proc.stdout != expected:
                raise SystemExit(f"OUTPUT MISMATCH: {w['name']} {config_label(*c[1:])}")
            # Every "name value" pair of the trace line, e.g. "depth 256 ... hit 946".
            line = re.search(rb'blame prefetch: (.*)', proc.stderr)
            counters[c] = None if not line else {
                k.decode(): (float(v) if b'.' in v else int(v))
                for k, v in re.findall(rb'([a-z_]+) ([\d.]+)', line.group(1))
                if k not in (b'threads',)}
        walls = {c: [] for c in configs}
        rss = {c: [] for c in configs}
        cpu = {c: [] for c in configs}
        for i in range(repeats):
            for c in random.Random(i).sample(configs, len(configs)):
                wall, peak, used = run_measured(cmd(*c), config_env(c))
                walls[c].append(wall)
                rss[c].append(peak)
                cpu[c].append(used)
        stock = statistics.median(walls[configs[0]])
        stock_rss = statistics.median(rss[configs[0]])
        stock_cpu = statistics.median(cpu[configs[0]])
        for c, values in walls.items():
            kind, threads, depth, workers = c
            if workers is None and threads is not None:
                workers = 0 if threads == 1 else threads
            median = statistics.median(values)
            peak = statistics.median(rss[c])
            row = dict(workload=w['name'], state=args.label, build=kind, threads=threads, depth=depth,
                       workers=workers, runs=len(values), median_ms=median * 1e3, min_ms=min(values) * 1e3,
                       walls_ms=[v * 1e3 for v in values],
                       cpu_ms=statistics.median(cpu[c]) * 1e3,
                       cpu_vs_stock=statistics.median(cpu[c]) / stock_cpu,
                       speedup_vs_stock=stock / median, rss_mb=peak / 2**20,
                       rss_vs_stock=peak / stock_rss, counters=counters.get(c),
                       **{k: w[k] for k in ('kind', 'bytes', 'lines', 'commits_touching') if k in w})
            results.append(row)
            label = config_label(threads, depth, c[3])
            extra = '' if not row['counters'] else ' ' + ' '.join(
                f'{k} {row["counters"][k]}' for k in ('depth', 'hit', 'waited', 'missed', 'dead')
                if k in row['counters'])
            print(f"{w['name'][:40]:40} {label:20} median {median*1e3:9.1f} ms  {stock/median:5.2f}x  "
                  f"rss {peak/2**20:7.1f} MB ({peak/stock_rss:4.2f}x){extra}", flush=True)
    json.dump(results, open(args.output, 'w'), indent=2)

if __name__ == '__main__':
    main()
