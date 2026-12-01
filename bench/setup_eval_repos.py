"""Clone the evaluation repositories, pin them, describe them and pick their workloads.

    python3 -m bench.setup_eval_repos [--root .bench-workloads-eval] [--out results/eval]
        [--only linux,llvm-project,sqlite] [-- extra select_workloads options]

Three repositories chosen to stress different parts of the speculative lookahead
(git.git, where the lookahead depths were tuned, is deliberately not one of them):
  linux         merge-heavy, large tree, files change in few of the commits walked
  llvm-project  linear history, very large tree, files change very rarely
  sqlite        small tree, large core files that change very often

Each is a full-history bare clone of the default branch into ROOT/<name>.git.
The commit is pinned in OUT/repos.json on the first run and reused afterwards,
so rerunning (even on another machine) benchmarks the same history. Writes:
  OUT/repos.json              url, revision and shape of each repository
  OUT/workloads_<name>.json   from bench.select_workloads
  OUT/matrix.json             input for bench.run_matrix
"""
import argparse
import json
import os
import subprocess
import sys
import time
from src.history import git_environment

REPOS = {
    'linux': dict(url='https://github.com/torvalds/linux.git',
                  condition='merge-heavy history, large tree, sparse changes per file'),
    'llvm-project': dict(url='https://github.com/llvm/llvm-project.git',
                         condition='linear history, very large tree, very sparse changes per file'),
    'sqlite': dict(url='https://github.com/sqlite/sqlite.git',
                   condition='small tree, large core files changed very often'),
}

def git(repo, *args):
    return subprocess.run(['git', '-C', repo, *args], capture_output=True, check=True,
                          env=git_environment()).stdout.decode().strip()

def clone(url, path):
    if os.path.exists(os.path.join(path, 'HEAD')):
        return
    tmp = path + '.partial'
    if os.path.exists(tmp):
        raise SystemExit(f'{tmp} exists from an interrupted clone: remove it and rerun')
    start = time.time()
    print(f'cloning {url} -> {path}', flush=True)
    subprocess.run(['git', 'clone', '--bare', '--single-branch', '--no-tags', url, tmp],
                   check=True, env=git_environment())
    if os.path.exists(os.path.join(tmp, 'shallow')):
        raise SystemExit(f'{tmp} is shallow; blame needs the full history')
    os.rename(tmp, path)
    print(f'cloned in {time.time() - start:.0f} s', flush=True)

def describe(repo, revision):
    count = lambda *a: int(git(repo, 'rev-list', '--count', *a, revision))
    pack = dict(line.split(': ') for line in git(repo, 'count-objects', '-v').splitlines())
    commits = count()
    merges = count('--merges')
    return dict(commits=commits, merges=merges, merge_fraction=merges / commits,
                first_parent_commits=count('--first-parent'),
                tree_files=len(git(repo, 'ls-tree', '-r', '--name-only', revision).splitlines()),
                pack_mib=int(pack['size-pack']) / 1024,
                commit_date=git(repo, 'log', '-1', '--format=%cI', revision))

def main():
    argv = sys.argv[1:]
    extra = argv[argv.index('--') + 1:] if '--' in argv else []
    argv = argv[:argv.index('--')] if '--' in argv else argv
    parser = argparse.ArgumentParser()
    parser.add_argument('--root', default='.bench-workloads-eval')
    parser.add_argument('--out', default='results/eval')
    parser.add_argument('--only', default=','.join(REPOS))
    args = parser.parse_args(argv)
    os.makedirs(args.root, exist_ok=True)
    os.makedirs(args.out, exist_ok=True)
    manifest_path = os.path.join(args.out, 'repos.json')
    manifest = json.load(open(manifest_path)) if os.path.exists(manifest_path) else {}

    for name in args.only.split(','):
        spec = REPOS[name]
        repo = os.path.abspath(os.path.join(args.root, name + '.git'))
        clone(spec['url'], repo)
        revision = manifest.get(name, {}).get('revision') or git(repo, 'rev-parse', 'HEAD')
        try:
            git(repo, 'cat-file', '-e', revision + '^{commit}')
        except subprocess.CalledProcessError:
            raise SystemExit(f'{name}: pinned revision {revision} is missing from {repo}')
        print(f'== {name} at {revision}: describing', flush=True)
        manifest[name] = dict(url=spec['url'], condition=spec['condition'], repo=repo,
                              revision=revision, **describe(repo, revision))
        print(json.dumps(manifest[name], indent=1), flush=True)
        json.dump(manifest, open(manifest_path, 'w'), indent=1)

        workloads = os.path.join(args.out, f'workloads_{name}.json')
        subprocess.run([sys.executable, '-m', 'bench.select_workloads', repo, name, workloads,
                        '--revision', revision, *extra], check=True)

    matrix = [dict(repo=entry['repo'], workloads=os.path.abspath(os.path.join(args.out, f'workloads_{name}.json')))
              for name, entry in manifest.items()
              if os.path.exists(os.path.join(args.out, f'workloads_{name}.json'))]
    json.dump(matrix, open(os.path.join(args.out, 'matrix.json'), 'w'), indent=1)
    print(f'matrix: {len(matrix)} repositories -> {os.path.join(args.out, "matrix.json")}')

if __name__ == '__main__':
    main()
