"""Phase profile of stock `git blame`, using a Git built with
results/git-profile/git-blame-profiling.patch (timers print to stderr when
PB_PROF is set). Runs stock and instrumented builds interleaved so the
timers' overhead can be checked; reports per-phase medians in milliseconds.

    python3 -m bench.git_blame_profile WORKLOADS.json STOCK_GIT INSTRUMENTED_GIT OUT.json [--repeats N]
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
    parser.add_argument('instrumented_git')
    parser.add_argument('output')
    parser.add_argument('--repeats', type=int, default=15)
    args = parser.parse_args()
    env = dict(git_environment(), PB_PROF='1')
    rows = []
    for w in json.load(open(args.workloads)):
        def cmd(binary):
            return [binary, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame',
                    '--porcelain', w['revision'], '--', w['path']]
        fields, wall = {}, {'stock': [], 'prof': []}
        for i in range(args.repeats):
            for which in random.Random(i).sample(['stock', 'prof'], 2):
                binary = args.stock_git if which == 'stock' else args.instrumented_git
                start = time.perf_counter()
                proc = subprocess.run(cmd(binary), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                      env=env, check=True)
                wall[which].append(time.perf_counter() - start)
                if which == 'prof':
                    for m in re.finditer(r'PBPROF (\S+) ([\d.]+)(?: calls (\d+))?', proc.stderr.decode()):
                        fields.setdefault(m[1], []).append(float(m[2]))
                        if m[3]:
                            fields.setdefault(m[1] + '_calls', []).append(int(m[3]))
        row = {k: statistics.median(v) for k, v in fields.items()}
        row['wall_stock'] = statistics.median(wall['stock']) * 1e3
        row['wall_prof'] = statistics.median(wall['prof']) * 1e3
        rows.append(dict(workload=w['name'], **row))
        print(w['name'], {k: round(v, 2) for k, v in row.items()}, flush=True)
    json.dump(rows, open(args.output, 'w'), indent=2)

if __name__ == '__main__':
    main()
