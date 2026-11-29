"""Plain wall-clock comparison: no time -l, no RSS sampler, stdout discarded.

bench.run's 5 ms psutil sampler and threaded stdout capture slow commands that
write a lot (native line-porcelain is ~3 MB on the generated workloads) more
than the custom worker's compact JSON, so its native/custom ratios are biased
toward the custom implementation. Use this for end-to-end ratios; correctness
is checked by bench.run.
"""
import argparse
import json
import random
import statistics
import subprocess
import sys
import time
from pathlib import Path
from src.history import GIT, git_environment

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--workloads', required=True)
    parser.add_argument('--repeats', type=int, default=15)
    parser.add_argument('--output')
    args = parser.parse_args()
    configurations = [('native', 1), ('sequential', 1), ('full', 8), ('windowed', 8)]
    results = []
    for w in json.loads(Path(args.workloads).read_text()):
        def command(mode, workers):
            if mode == 'native':
                return [GIT, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame',
                        '--line-porcelain', w['revision'], '--', w['path']]
            return [sys.executable, '-m', 'bench.worker', w['repo'], w['revision'], w['path'],
                    '--mode', mode, '--workers', str(workers)]
        walls = {c: [] for c in configurations}
        for c in configurations:  # warm-up
            subprocess.run(command(*c), stdout=subprocess.DEVNULL, check=True, env=git_environment())
        for repeat in range(args.repeats):
            order = configurations.copy()
            random.Random(20261129 + repeat).shuffle(order)
            for c in order:
                start = time.perf_counter()
                subprocess.run(command(*c), stdout=subprocess.DEVNULL, check=True, env=git_environment())
                walls[c].append(time.perf_counter() - start)
        native = statistics.median(walls[('native', 1)])
        for (mode, workers), values in walls.items():
            name = mode if mode in ('native', 'sequential') else f'{mode}-{workers}'
            median = statistics.median(values)
            results.append(dict(workload=w['name'], configuration=name, runs=len(values),
                                median_seconds=median, min_seconds=min(values),
                                native_over_custom=native / median))
            print(f"{w['name']:15} {name:11} median {median*1000:7.1f} ms  "
                  f"min {min(values)*1000:7.1f} ms  native/custom {native/median:5.2f}x", flush=True)
    if args.output:
        Path(args.output).write_text(json.dumps(results, indent=2) + '\n')

if __name__ == '__main__':
    main()
