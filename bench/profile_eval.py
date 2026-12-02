"""Phase profile of stock blame on the evaluation's hot files, for their Amdahl bounds.

    caffeinate -i python3 -m bench.profile_eval [--repos sqlite,linux,llvm-project]
        [--states none,bloom] [--stock GIT] [--prof GIT] [--repeats 3] [--out results/eval/profile]

For each repository and commit-graph state, sets the state and runs
bench.git_blame_profile on OUT/../workloads_<repo>_hot.json with stock Git and
the instrumented build (results/git-profile/git-blame-profiling.patch).
Finished files are skipped. The xdiff share of each blame (diff time minus the
serial blame_chunk_cb callback, over stock wall time) gives the Amdahl bound
for parallelizing xdiff alone; bench.eval_figures turns it into bounds.csv.
"""
import argparse
import os
import subprocess
import sys
from bench.run_matrix import set_state

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--repos', default='sqlite,linux,llvm-project')
    parser.add_argument('--states', default='none,bloom')
    parser.add_argument('--stock', default='.bench-workloads-eval/bin/stock/git')
    parser.add_argument('--prof', default='.bench-workloads-eval/build/git-prof/git')
    parser.add_argument('--repeats', default='3')
    parser.add_argument('--out', default='results/eval/profile')
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    stock, prof = os.path.abspath(args.stock), os.path.abspath(args.prof)
    for repo in args.repos.split(','):
        workloads = os.path.join(os.path.dirname(args.out.rstrip('/')), f'workloads_{repo}_hot.json')
        repo_path = os.path.abspath(f'.bench-workloads-eval/{repo}.git')
        for state in args.states.split(','):
            path = os.path.join(args.out, f'{repo}_{state}.json')
            if os.path.exists(path):
                continue
            print(f'{repo} {state}: profiling', flush=True)
            set_state(stock, repo_path, state)
            subprocess.run([sys.executable, '-m', 'bench.git_blame_profile', workloads, stock, prof,
                            path + '.tmp', '--repeats', args.repeats], check=True)
            os.replace(path + '.tmp', path)

if __name__ == '__main__':
    main()
