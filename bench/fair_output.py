"""Fair output-cost comparison (uninstrumented, stdout discarded, 0-mismatch verified)."""
import argparse
import json
import random
import statistics
import subprocess
import time
from pathlib import Path
from src.history import GIT, git_environment
from src.oracle import blame, parse as parse_porcelain


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--workloads', required=True)
    parser.add_argument('--binary', default='native/pb_blame')
    parser.add_argument('--repeats', type=int, default=15)
    parser.add_argument('--output', default='results/v3/fair_output.json')
    args = parser.parse_args()

    configs = [
        ('git_line_porcelain', 'git', '--line-porcelain'),
        ('git_porcelain', 'git', '--porcelain'),
        ('v3_full_8_line_porcelain', 'full', 'line-porcelain'),
        ('v3_win_8_line_porcelain', 'windowed', 'line-porcelain'),
        ('v3_full_8_porcelain', 'full', 'porcelain'),
        ('v3_win_8_porcelain', 'windowed', 'porcelain'),
        ('v3_full_8_json', 'full', 'json'),
        ('v3_win_8_json', 'windowed', 'json'),
    ]

    results = []
    for w in json.loads(Path(args.workloads).read_text()):
        expected = [list(x) for x in blame(w['repo'], w['revision'], w['path'])]

        def command(kind, fmt):
            if kind == 'git':
                return [GIT, '-c', 'core.attributesFile=/dev/null', '-C', w['repo'],
                        'blame', fmt, w['revision'], '--', w['path']]
            return [args.binary, w['repo'], w['revision'], w['path'],
                    '--mode', kind, '--workers', '8', '--backend', 'native', '--format', fmt]

        out_bytes = {}
        for cname, kind, fmt in configs:
            raw = subprocess.check_output(command(kind, fmt), env=git_environment())
            out_bytes[cname] = len(raw)
            if fmt == 'json':
                actual = json.loads(raw)['attribution']
            else:
                actual = [list(x) for x in parse_porcelain(raw)]
            if actual != expected:
                raise AssertionError(f'Mismatch on {w["name"]} {cname}')

        walls = {c[0]: [] for c in configs}
        for cname, kind, fmt in configs:
            subprocess.run(command(kind, fmt), stdout=subprocess.DEVNULL, check=True, env=git_environment())

        for repeat in range(args.repeats):
            order = configs.copy()
            random.Random(20261130 + repeat).shuffle(order)
            for cname, kind, fmt in order:
                t0 = time.perf_counter()
                subprocess.run(command(kind, fmt), stdout=subprocess.DEVNULL, check=True, env=git_environment())
                walls[cname].append(time.perf_counter() - t0)

        git_lp = statistics.median(walls['git_line_porcelain'])
        git_p = statistics.median(walls['git_porcelain'])
        print(f"=== {w['name']} ===", flush=True)
        for cname, _, _ in configs:
            med = statistics.median(walls[cname])
            results.append({
                'workload': w['name'],
                'configuration': cname,
                'runs': len(walls[cname]),
                'output_bytes': out_bytes[cname],
                'median_seconds': med,
                'min_seconds': min(walls[cname]),
                'vs_git_line_porcelain': git_lp / med,
                'vs_git_porcelain': git_p / med,
            })
            print(f"  {cname:26s} median {med*1000:6.1f} ms  {out_bytes[cname]:>9,d} B  "
                  f"vs_lp {git_lp/med:5.2f}x  vs_p {git_p/med:5.2f}x", flush=True)

    out_path = Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(results, indent=2) + '\n')


if __name__ == '__main__':
    main()
