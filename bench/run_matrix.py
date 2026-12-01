"""Run bench.git_blame_threads over several repositories in each commit-graph state.

    python3 -m bench.run_matrix MATRIX.json STOCK_GIT PATCHED_GIT OUT_DIR \
        [--states none,plain,bloom] [-- extra git_blame_threads options]

MATRIX.json lists {"repo": PATH, "workloads": WORKLOADS.json}. For each repo
and state, the repository's commit-graph is replaced (using STOCK_GIT):
  none   no commit-graph file at all (a fresh clone)
  plain  commit-graph without changed-path Bloom filters (what `git gc` writes)
  bloom  commit-graph with changed-path Bloom filters (--changed-paths)
Results go to OUT_DIR/<repo name>_<state>.json.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from src.history import git_environment

def set_state(git, repo, state):
    env = git_environment()
    objects = subprocess.run([git, '-C', repo, 'rev-parse', '--git-path', 'objects'], env=env,
                             capture_output=True, check=True, text=True).stdout.strip()
    info = os.path.join(repo, objects, 'info') if not os.path.isabs(objects) else os.path.join(objects, 'info')
    for name in ('commit-graph', 'commit-graphs'):
        path = os.path.join(info, name)
        if os.path.isdir(path):
            shutil.rmtree(path)
        elif os.path.exists(path):
            os.remove(path)
    if state != 'none':
        flag = '--changed-paths' if state == 'bloom' else '--no-changed-paths'
        subprocess.run([git, '-C', repo, 'commit-graph', 'write', '--reachable', flag],
                       env=env, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def main():
    argv = sys.argv[1:]
    extra = argv[argv.index('--') + 1:] if '--' in argv else []
    argv = argv[:argv.index('--')] if '--' in argv else argv
    parser = argparse.ArgumentParser()
    parser.add_argument('matrix')
    parser.add_argument('stock_git')
    parser.add_argument('patched_git')
    parser.add_argument('out_dir')
    parser.add_argument('--states', default='none,plain,bloom')
    args = parser.parse_args(argv)
    os.makedirs(args.out_dir, exist_ok=True)
    for entry in json.load(open(args.matrix)):
        name = os.path.basename(entry['repo'].rstrip('/')).removesuffix('.git')
        for state in args.states.split(','):
            out = os.path.join(args.out_dir, f'{name}_{state}.json')
            if os.path.exists(out):
                print(f'== {name} {state}: already done', flush=True)
                continue
            start = time.time()
            set_state(args.stock_git, entry['repo'], state)
            print(f'== {name} {state} (commit-graph ready in {time.time() - start:.0f} s)', flush=True)
            subprocess.run([sys.executable, '-m', 'bench.git_blame_threads', entry['workloads'],
                            args.stock_git, args.patched_git, out + '.tmp', '--label', state, *extra],
                           check=True)
            os.replace(out + '.tmp', out)

if __name__ == '__main__':
    main()
