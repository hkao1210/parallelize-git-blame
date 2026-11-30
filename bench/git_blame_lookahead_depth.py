"""Sweep the --threads patch's lookahead depth (GIT_TEST_BLAME_LOOKAHEAD).

    python3 -m bench.git_blame_lookahead_depth WORKLOADS.json PATCHED_GIT \
        [--depths 8,16,64,256,1024] [--threads 8] [--repeats 5]

The first row of each workload is the stock code path (--threads=1).
"""
import argparse
import json
import statistics
import subprocess
import time
from src.history import git_environment

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('workloads')
    parser.add_argument('patched_git')
    parser.add_argument('--depths', default='8,16,64,256,1024')
    parser.add_argument('--threads', type=int, default=8)
    parser.add_argument('--repeats', type=int, default=5)
    args = parser.parse_args()
    for w in json.load(open(args.workloads)):
        for depth in [None] + [int(d) for d in args.depths.split(',')]:
            env = git_environment({} if depth is None else {'GIT_TEST_BLAME_LOOKAHEAD': str(depth)})
            threads = 1 if depth is None else args.threads
            cmd = [args.patched_git, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame',
                   '--porcelain', f'--threads={threads}', w['revision'], '--', w['path']]
            walls = []
            for _ in range(args.repeats):
                start = time.perf_counter()
                subprocess.run(cmd, stdout=subprocess.DEVNULL, env=env, check=True)
                walls.append(time.perf_counter() - start)
            label = 'stock path' if depth is None else f'depth {depth}'
            print(f"{w['name']:22} {label:12} median {statistics.median(walls)*1e3:8.1f} ms", flush=True)

if __name__ == '__main__':
    main()
