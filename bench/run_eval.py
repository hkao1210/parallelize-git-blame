"""Run the paper's evaluation: depth sweep, thread scaling and depth x threads grid.

    caffeinate -i python3 -m bench.run_eval [--repos sqlite,llvm-project,linux]
        [--phases depth,threads,grid] [--stock GIT] [--patched GIT] [--out results/eval]

Reads OUT/matrix.json and OUT/workloads_<repo>.json (bench.setup_eval_repos).
For each repository and commit-graph state (none, plain, bloom), the state is
set once and then every phase runs in it, each phase as one
bench.git_blame_threads invocation:

  depth    --threads 4 --depths 8,16,64,256,1024,default   -> OUT/depth/<repo>_<state>.json
  threads  --threads 1,2,4,8 (default depth)                -> OUT/threads/<repo>_<state>.json
  grid     --threads 1,2,4,8 --depths 8,16,64,256,1024, hot files only, only in
           GRID_CONDITIONS                                  -> OUT/grid/<repo>_<state>.json
  adaptive --threads 4 --depths 16,256,default (default = adaptive depth)
                                                            -> OUT/adaptive/<repo>_<state>.json
  threads_adaptive  --threads 1,2,4,8 (adaptive)            -> OUT/threads_adaptive/<repo>_<state>.json
  workers  --threads 1,2:1,2,4,8 (default depth; 2:1 = one worker), with CPU
           time                                             -> OUT/workers/<repo>_<state>.json

The depth, threads and grid phases ran with the fixed-depth patch
(.bench-workloads-eval/bin/pblame/git); the adaptive phases run with
  --phases adaptive,threads_adaptive --stock .bench-workloads-eval/bin/stock2/git
  --patched .bench-workloads-eval/bin/adaptive/git

Finished files are skipped, so an interrupted run resumes where it stopped.
Run nothing else on the machine meanwhile: timings are wall-clock. caffeinate -i
keeps a Mac from idle-sleeping during the run.
"""
import argparse
import datetime
import json
import os
import subprocess
import sys
import time
from bench.run_matrix import set_state

STATES = ('none', 'plain', 'bloom')
DEPTHS = '8,16,64,256,1024'
# Extremes of lookahead cost, one per history shape (docs/evaluation.md): merge-heavy
# with the costliest steps, small tree with the cheapest, linear with the most commits per diff.
GRID_CONDITIONS = {('sqlite', 'bloom'), ('linux', 'none'), ('llvm-project', 'bloom'), ('linux', 'bloom')}
COMMON = ['--repeats', '7', '--min-repeats', '3', '--budget', '30']
PHASES = {
    'depth': ['--threads', '4', '--depths', DEPTHS + ',default'],
    'threads': ['--threads', '1,2,4,8'],
    'grid': ['--threads', '1,2,4,8', '--depths', DEPTHS],
    # Adaptive depth (the default since the adaptive patch) against the old
    # fixed rule, same binary and session: run with --patched pointing at it.
    'adaptive': ['--threads', '4', '--depths', '16,256,default'],
    'threads_adaptive': ['--threads', '1,2,4,8'],
    # Stock code path, then 1, 2, 4 and 8 workers at the default depth, with
    # CPU time: 2:1 is --threads=2 with GIT_TEST_BLAME_WORKERS=1 (one worker).
    'workers': ['--threads', '1,2:1,2,4,8'],
}

def log(message, path):
    line = f'{datetime.datetime.now():%Y-%m-%d %H:%M:%S} {message}'
    print(line, flush=True)
    with open(path, 'a') as f:
        f.write(line + '\n')

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--repos', default='sqlite,llvm-project,linux')
    parser.add_argument('--phases', default='depth,threads,grid')
    parser.add_argument('--states', default=','.join(STATES))
    parser.add_argument('--stock', default='.bench-workloads-eval/bin/stock/git')
    parser.add_argument('--patched', default='.bench-workloads-eval/bin/pblame/git')
    parser.add_argument('--out', default='results/eval')
    args = parser.parse_args()
    manifest = json.load(open(os.path.join(args.out, 'repos.json')))
    logfile = os.path.join(args.out, 'run.log')
    stock, patched = os.path.abspath(args.stock), os.path.abspath(args.patched)
    for phase in args.phases.split(','):
        os.makedirs(os.path.join(args.out, phase), exist_ok=True)

    for repo in args.repos.split(','):
        if repo not in manifest:
            log(f'{repo}: not in repos.json, skipped (run bench.setup_eval_repos)', logfile)
            continue
        workloads = os.path.join(args.out, f'workloads_{repo}.json')
        hot = os.path.join(args.out, f'workloads_{repo}_hot.json')
        json.dump([w for w in json.load(open(workloads)) if w.get('kind') == 'hot'], open(hot, 'w'), indent=1)
        for state in args.states.split(','):
            todo = [p for p in args.phases.split(',')
                    if (p != 'grid' or (repo, state) in GRID_CONDITIONS)
                    and not os.path.exists(os.path.join(args.out, p, f'{repo}_{state}.json'))]
            if not todo:
                continue
            start = time.time()
            set_state(stock, manifest[repo]['repo'], state)
            log(f'{repo} {state}: commit-graph state set in {time.time() - start:.0f} s', logfile)
            for phase in todo:
                out = os.path.join(args.out, phase, f'{repo}_{state}.json')
                start = time.time()
                log(f'{repo} {state} {phase}: start', logfile)
                subprocess.run([sys.executable, '-m', 'bench.git_blame_threads',
                                hot if phase == 'grid' else workloads, stock, patched, out + '.tmp',
                                '--label', state, *COMMON, *PHASES[phase]], check=True)
                os.replace(out + '.tmp', out)
                log(f'{repo} {state} {phase}: done in {(time.time() - start) / 60:.1f} min', logfile)

if __name__ == '__main__':
    main()
