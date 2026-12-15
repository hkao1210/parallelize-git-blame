"""Eager-diffing baseline (rebuttal: reviewers 5TvX W3/Q3, LKfH W3).

    ulimit -s 65520; .bench-workloads-eval/on_ac.sh results/eval/eager/run.log python3 -m bench.run_eager
    python3 -m bench.run_eager --summary

The larger stack is needed for eager only: prefetch_mark_dead and
prefetch_child_resolved recurse once per origin in a dead chain, which is
bounded by the depth (at most 1024 in the paper) but reaches ~265k origins on
llvm-project's linear history with no cap, overflowing the default 8 MiB
stack (SIGSEGV). The stack size does not change the binary or its timings.

Eager = the patch with no depth cap (GIT_TEST_BLAME_LOOKAHEAD=1e9): on the
first step the lookahead walks the file's whole history and queues every diff
before the main loop has resolved anything, so liveness never prunes. Same
binary as the paper, so only the depth policy differs. Each workload runs
stock, default depth, depth 1024 and eager at 4 workers, interleaved, with the
paper's repeats (7, min 3, 30 s budget) and byte-for-byte output checks.

Progress is saved per workload in OUT/<repo>_<state>/<index>.json, so an
interrupted run resumes at the next unfinished workload. Order: hot files in
all 9 conditions first (the Table 3 numbers), then random files.
"""
import argparse
import datetime
import json
import math
import os
import subprocess
import sys
import tempfile
from bench.run_matrix import set_state

EAGER = 1000000000
REPOS = ('sqlite', 'linux', 'llvm-project')
STATES = ('none', 'plain', 'bloom')
ARGS = ['--threads', '4', '--depths', f'default,1024,{EAGER}',
        '--repeats', '7', '--min-repeats', '3', '--budget', '30']

def log(message, path):
    line = f'{datetime.datetime.now():%Y-%m-%d %H:%M:%S} {message}'
    print(line, flush=True)
    with open(path, 'a') as f:
        f.write(line + '\n')

def run(args):
    manifest = json.load(open('results/eval/repos.json'))
    logfile = os.path.join(args.out, 'run.log')
    stock, patched = os.path.abspath(args.stock), os.path.abspath(args.patched)
    current = None
    for kind in ('hot', 'random'):
        for repo in REPOS:
            workloads = json.load(open(f'results/eval/workloads_{repo}.json'))
            for state in STATES:
                folder = os.path.join(args.out, f'{repo}_{state}')
                os.makedirs(folder, exist_ok=True)
                for index, w in enumerate(workloads):
                    out = os.path.join(folder, f'{index:02d}.json')
                    if not w['kind'].startswith(kind) or os.path.exists(out):
                        continue
                    if current != (repo, state):
                        set_state(stock, manifest[repo]['repo'], state)
                        current = (repo, state)
                        log(f'{repo} {state}: commit-graph state set', logfile)
                    with tempfile.NamedTemporaryFile('w', suffix='.json', delete=False) as f:
                        json.dump([w], f)
                    log(f'{repo} {state} {kind} {w["path"]}: start', logfile)
                    subprocess.run([sys.executable, '-m', 'bench.git_blame_threads', f.name, stock, patched,
                                    out + '.tmp', '--label', state, *ARGS], check=True)
                    os.replace(out + '.tmp', out)
                    os.remove(f.name)
                    log(f'{repo} {state} {kind} {w["path"]}: done', logfile)
    log('all done', logfile)

def geomean(values):
    return math.exp(sum(math.log(v) for v in values) / len(values)) if values else float('nan')

def summary(args):
    """Per condition and file kind: geometric-mean speedup and peak memory vs stock."""
    configs = (('default', None), ('1024', 1024), ('eager', EAGER))
    print(f'{"condition":<20} {"files":<7} {"n":>2}  ' + '  '.join(f'{c:>14}' for c, _ in configs)
          + '   (speedup / memory vs stock)')
    for repo in REPOS:
        for state in STATES:
            folder = os.path.join(args.out, f'{repo}_{state}')
            if not os.path.isdir(folder):
                continue
            rows = [r for name in sorted(os.listdir(folder)) if name.endswith('.json')
                    for r in json.load(open(os.path.join(folder, name)))]
            for kind in ('hot', 'random'):
                sel = [r for r in rows if r['kind'].startswith(kind) and r['build'] == 'patched']
                if not sel:
                    continue
                n = len({r['workload'] for r in sel})
                cells = []
                for _, depth in configs:
                    pick = [r for r in sel if r['depth'] == depth]
                    cells.append(f'{geomean([r["speedup_vs_stock"] for r in pick]):5.2f}x / '
                                 f'{geomean([r["rss_vs_stock"] for r in pick]):4.1f}x')
                print(f'{repo + " " + state:<20} {kind:<7} {n:>2}  ' + '  '.join(f'{c:>14}' for c in cells))

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--stock', default='.bench-workloads-eval/bin/stock/git')
    parser.add_argument('--patched', default='.bench-workloads-eval/bin/pblame/git')
    parser.add_argument('--out', default='results/eval/eager')
    parser.add_argument('--summary', action='store_true')
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    summary(args) if args.summary else run(args)

if __name__ == '__main__':
    main()
