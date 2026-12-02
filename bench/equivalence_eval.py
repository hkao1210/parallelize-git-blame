"""Byte-for-byte option sweep on the evaluation repositories (RQ1).

    python3 -m bench.equivalence_eval [--repos sqlite,linux,llvm-project] [--states bloom,none]
        [--stock GIT] [--patched GIT] [--threads 8] [--max-stock-s 5] [--out results/eval/equivalence_eval.json]

For every workload of each repository (results/eval/workloads_<repo>.json) and
each commit-graph state, runs stock git blame and the patched build with
--threads=N at its default depth under the same seven option sets as
bench/git_blame_equivalence.sh (git.git), and compares stdout, stderr and exit
status. The revision range of the last set is the workload revision's last
200 first-parent commits. Workloads whose stock default blame takes longer than
--max-stock-s are skipped (listed in the output). Exits non-zero on any mismatch.
"""
import argparse
import json
import subprocess
import sys
import time
from bench.run_matrix import set_state
from src.history import git_environment

SETS = [[], ['--line-porcelain'], ['-w'], ['--diff-algorithm=histogram'], ['-L', '1,80'],
        ['--first-parent'], ['--root', 'RANGE']]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--repos', default='sqlite,linux,llvm-project')
    parser.add_argument('--states', default='bloom,none')
    parser.add_argument('--stock', default='.bench-workloads-eval/bin/stock/git')
    parser.add_argument('--patched', default='.bench-workloads-eval/bin/pblame/git')
    parser.add_argument('--threads', default='8')
    parser.add_argument('--max-stock-s', type=float, default=5.0)
    parser.add_argument('--out', default='results/eval/equivalence_eval.json')
    args = parser.parse_args()
    env = git_environment()
    manifest = json.load(open('results/eval/repos.json'))
    report = dict(threads=int(args.threads), sets=[' '.join(s) for s in SETS], runs=[], skipped=[], mismatches=[])
    for repo in args.repos.split(','):
        path = manifest[repo]['repo']
        workloads = json.load(open(f'results/eval/workloads_{repo}.json'))
        for state in args.states.split(','):
            set_state(args.stock, path, state)
            for w in workloads:
                rev = w['revision']
                base = ['-c', 'core.attributesFile=/dev/null', '-C', w['repo'], 'blame']
                start = time.perf_counter()
                subprocess.run([args.stock, *base, rev, '--', w['path']], env=env,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if time.perf_counter() - start > args.max_stock_s:
                    report['skipped'].append(dict(repo=repo, state=state, workload=w['name']))
                    continue
                for s in SETS:
                    opts = [f'{rev}~200..{rev}' if o == 'RANGE' else o for o in s]
                    tail = opts if 'RANGE' in s else [*opts, rev]
                    a = subprocess.run([args.stock, *base, *tail, '--', w['path']], env=env, capture_output=True)
                    b = subprocess.run([args.patched, *base, f'--threads={args.threads}', *tail, '--', w['path']],
                                       env=env, capture_output=True)
                    same = (a.stdout, a.stderr, a.returncode) == (b.stdout, b.stderr, b.returncode)
                    entry = dict(repo=repo, state=state, workload=w['name'], options=' '.join(s),
                                 stock_exit=a.returncode, same=same)
                    report['runs'].append(entry)
                    if not same:
                        report['mismatches'].append(entry)
                        print('MISMATCH', entry, flush=True)
            print(f'{repo} {state}: {sum(r["repo"] == repo and r["state"] == state for r in report["runs"])} '
                  f'blames compared', flush=True)
    report['compared'] = len(report['runs'])
    report['stock_failed'] = sum(r['stock_exit'] != 0 for r in report['runs'])
    json.dump(report, open(args.out, 'w'), indent=1)
    print(f"compared {report['compared']} blames: {len(report['mismatches'])} mismatches, "
          f"{report['stock_failed']} where stock itself failed, {len(report['skipped'])} workloads skipped")
    sys.exit(1 if report['mismatches'] else 0)

if __name__ == '__main__':
    main()
