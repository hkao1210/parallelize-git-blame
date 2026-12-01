"""Pick blame workloads from a repository: hot files plus a size-stratified random sample.

    python3 -m bench.select_workloads REPO NAME OUT.json [--revision HEAD]
        [--hot 5] [--random 12] [--include REGEX] [--recent 20000] [--seed 1]

Hot files: the most-changed files among the last --recent commits that are at
least 16 KiB (big files that change often: the best case for threaded diffs).
Random files: drawn evenly from four size buckets (1-4, 4-16, 16-64, >=64 KiB),
excluding the hot ones, so typical files are represented, not just the best case.
Each entry records the file's size, line count and how many commits change it.
"""
import argparse
import collections
import json
import random
import re
import subprocess
from src.history import git_environment

BUCKETS = [(1 << 10, 4 << 10), (4 << 10, 16 << 10), (16 << 10, 64 << 10), (64 << 10, 1 << 40)]

def git(repo, *args, data=None):
    return subprocess.run(['git', '-C', repo, *args], input=data, capture_output=True,
                          check=True, env=git_environment()).stdout

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('repo')
    parser.add_argument('name')
    parser.add_argument('output')
    parser.add_argument('--revision', default='HEAD')
    parser.add_argument('--hot', type=int, default=5)
    parser.add_argument('--random', type=int, default=12)
    parser.add_argument('--include', default=r'\.(c|h|cc|cpp|hpp|py|rs|go|java|js|ts|rb|sh|pl|md|txt|adoc|y|l)$')
    parser.add_argument('--recent', type=int, default=20000)
    parser.add_argument('--seed', type=int, default=1)
    args = parser.parse_args()
    revision = git(args.repo, 'rev-parse', args.revision + '^{commit}').decode().strip()
    include = re.compile(args.include)

    sizes = {}
    for line in git(args.repo, 'ls-tree', '-r', '-l', '-z', revision).split(b'\0'):
        if not line:
            continue
        meta, path = line.split(b'\t', 1)
        _, kind, _, size = meta.split()
        path = path.decode('utf-8', 'surrogateescape')
        if kind == b'blob' and size != b'-' and int(size) >= 1024 and include.search(path):
            sizes[path] = int(size)

    touches = collections.Counter(
        p for p in git(args.repo, 'log', '-n', str(args.recent), '--format=', '--name-only',
                       '--no-renames', revision).decode('utf-8', 'surrogateescape').splitlines()
        if p in sizes)
    hot = [p for p, _ in sorted(((p, n) for p, n in touches.items() if sizes[p] >= 16 << 10),
                                key=lambda pn: (-pn[1], pn[0]))[:args.hot]]

    rng = random.Random(args.seed)
    chosen = [(p, 'hot') for p in hot]
    per_bucket = args.random // len(BUCKETS)
    for lo, hi in BUCKETS:
        pool = sorted(p for p, s in sizes.items() if lo <= s < hi and p not in hot)
        label = f'random {lo >> 10}+KiB' if hi > 1 << 30 else f'random {lo >> 10}-{hi >> 10}KiB'
        chosen += [(p, label) for p in rng.sample(pool, min(per_bucket, len(pool)))]

    workloads = []
    for path, kind in chosen:
        lines = git(args.repo, 'cat-file', 'blob', f'{revision}:{path}').count(b'\n')
        commits = int(git(args.repo, 'rev-list', '--count', revision, '--', path))
        workloads.append(dict(name=f'{args.name}:{path}', repo=args.repo, revision=revision,
                              path=path, kind=kind, bytes=sizes[path], lines=lines,
                              commits_touching=commits))
        print(f'{kind:18} {commits:6} commits {lines:7} lines  {path}', flush=True)
    json.dump(workloads, open(args.output, 'w'), indent=1)

if __name__ == '__main__':
    main()
