"""Tune the adaptive lookahead depth on git.git (never on the evaluation repositories).

    python3 -m bench.tune_adaptive [--states none,plain,bloom] [--out results/tune/<label>]
        [--stock GIT] [--patched GIT] [--label NAME]

For each commit-graph state of the tuning repository, runs
bench.git_blame_threads on results/tune/workloads_gitgit.json at 4 threads with
fixed depths 16, 64, 256, 1024 and the adaptive default, then prints, per
state, the geometric-mean speedup of each configuration over hot and random
files and how close the adaptive default comes to the best fixed depth.
"""
import argparse
import collections
import json
import math
import os
import subprocess
import sys
from bench.run_matrix import set_state

def geomean(values):
    return math.exp(sum(math.log(v) for v in values) / len(values)) if values else float('nan')

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--states', default='none,plain,bloom')
    parser.add_argument('--workloads', default='results/tune/workloads_gitgit.json')
    parser.add_argument('--repo', default='.bench-workloads-eval/tune/git.git')
    parser.add_argument('--stock', default='.bench-workloads-eval/build/git-src/git')
    parser.add_argument('--patched', default='.bench-workloads-eval/build/git-adaptive/git')
    parser.add_argument('--label', default='adaptive')
    parser.add_argument('--repeats', default='3')
    args = parser.parse_args()
    out = os.path.join('results/tune', args.label)
    os.makedirs(out, exist_ok=True)
    stock, patched = os.path.abspath(args.stock), os.path.abspath(args.patched)
    for state in args.states.split(','):
        path = os.path.join(out, f'gitgit_{state}.json')
        if not os.path.exists(path):
            set_state(stock, os.path.abspath(args.repo), state)
            subprocess.run([sys.executable, '-m', 'bench.git_blame_threads', args.workloads, stock, patched,
                            path + '.tmp', '--label', state, '--threads', '4',
                            '--depths', '16,64,256,1024,default', '--repeats', args.repeats,
                            '--min-repeats', '3', '--budget', '10'],
                           check=True, stdout=subprocess.DEVNULL)
            os.replace(path + '.tmp', path)
        rows = [r for r in json.load(open(path)) if r['build'] == 'patched']
        by = collections.defaultdict(list)
        for r in rows:
            by[(r['kind'] == 'hot', r['depth'])].append(r['speedup_vs_stock'])
        print(f'== {state}')
        for hot in (True, False):
            cells = {d: geomean(by[(hot, d)]) for d in (16, 64, 256, 1024, None)}
            best = max((v, d) for d, v in cells.items() if d)
            print(f"  {'hot   ' if hot else 'random'} " +
                  ' '.join(f'{d}:{v:.3f}' for d, v in cells.items() if d) +
                  f"  adaptive:{cells[None]:.3f}  best fixed {best[1]}:{best[0]:.3f}")
        for r in rows:
            if r['depth'] is None and r['counters']:
                c = r['counters']
                print(f"    {r['workload'][-34:]:34s} {r['speedup_vs_stock']:.2f}  depth {c.get('depth')} "
                      f"[{c.get('depth_lo')}-{c.get('depth_hi')}] grows {c.get('grows')} shrinks {c.get('shrinks')} "
                      f"gain_ms {c.get('gain_ms')} dead_exp {c.get('dead_expanded')}")

if __name__ == '__main__':
    main()
