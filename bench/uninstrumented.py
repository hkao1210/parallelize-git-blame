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
    parser.add_argument('--binary')
    parser.add_argument('--backend')
    parser.add_argument('--all-workers', action='store_true')
    parser.add_argument('--breakdown-output')
    args = parser.parse_args()
    if args.all_workers:
        configurations = [('native', 1), ('sequential', 1)] + [
            (mode, n) for mode in ('full', 'windowed') for n in (1, 2, 4, 8)
        ]
    else:
        configurations = [('native', 1), ('sequential', 1), ('full', 8), ('windowed', 8)]
    results = []
    breakdowns = []
    for w in json.loads(Path(args.workloads).read_text()):
        def command(mode, workers):
            if mode == 'native':
                return [GIT, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame',
                        '--line-porcelain', w['revision'], '--', w['path']]
            if args.binary:
                cmd = [args.binary, w['repo'], w['revision'], w['path'],
                       '--mode', mode, '--workers', str(workers)]
                if args.backend:
                    cmd.extend(['--backend', args.backend])
                return cmd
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
        if args.breakdown_output:
            for mode, workers in configurations:
                if mode == 'native':
                    continue
                name = mode if mode == 'sequential' else f'{mode}-{workers}'
                samples = []
                for _ in range(5):
                    out = subprocess.check_output(command(mode, workers), env=git_environment())
                    samples.append(json.loads(out)['stats'])
                med_stats = {}
                for k, v in samples[0].items():
                    if isinstance(v, (int, float)):
                        med_stats[k] = statistics.median(s[k] for s in samples)
                    else:
                        med_stats[k] = v
                breakdowns.append(dict(workload=w['name'], configuration=name, runs=len(samples), stats=med_stats))
    if args.output:
        out_path = Path(args.output)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(results, indent=2) + '\n')
    if args.breakdown_output:
        bd_path = Path(args.breakdown_output)
        bd_path.parent.mkdir(parents=True, exist_ok=True)
        bd_path.write_text(json.dumps(breakdowns, indent=2) + '\n')

if __name__ == '__main__':
    main()
