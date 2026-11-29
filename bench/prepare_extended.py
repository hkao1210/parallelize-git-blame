"""Prepare extended 9-workload benchmark manifest (original 4 + deeper real/generated)."""
import argparse
import json
from pathlib import Path
from src.history import git
from tests.fixtures import create


def generate_deep_repo(repo: Path, rewrite: bool, revisions: int = 256, lines: int = 16000) -> str:
    if (repo / '.git').exists():
        return git(repo, 'rev-parse', 'HEAD').decode().strip()
    content = [f'line {i:05d} original\n'.encode() for i in range(lines)]
    versions = [b''.join(content)]
    for revision in range(1, revisions):
        for offset in range(64):
            pos = (revision * 131 + offset) % len(content)
            content[pos] = f'line {pos:05d} edit {revision}\n'.encode()
        if rewrite and revision == 250:
            content = [f'rewritten {i:05d} revision 250\n'.encode() for i in range(len(content))]
        versions.append(b''.join(content))
    commits = create(repo, versions)
    git(repo, 'repack', '-adq')
    return commits[-1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--zlib', default='.bench-workloads/zlib')
    parser.add_argument('--workloads-root', default='.bench-workloads')
    parser.add_argument('--output', default='results/v3/workloads_extended.json')
    args = parser.parse_args()

    root = Path(args.workloads_root)
    zlib_repo = Path(args.zlib)
    rows = git(zlib_repo, 'rev-list', '--first-parent', '--reverse', '--parents', 'HEAD').decode().splitlines()
    prefix = []
    for row in rows:
        fields = row.split()
        if len(fields) > 2:
            break
        prefix.append(fields[0])

    deep_persistent_rev = generate_deep_repo(root / 'deep_persistent', rewrite=False)
    deep_rewrite_rev = generate_deep_repo(root / 'deep_rewrite', rewrite=True)

    specs = [
        ('zlib_deflate', 'real', str(zlib_repo), prefix[127], 'deflate.c',
         '128th commit of zlib initial linear prefix'),
        ('zlib_inflate', 'real', str(zlib_repo), prefix[127], 'inflate.c',
         '128th commit of zlib initial linear prefix'),
        ('persistent', 'generated', str(root / 'persistent'),
         git(root / 'persistent', 'rev-parse', 'HEAD').decode().strip(), 'file.txt',
         '48 revisions, 12000 lines, 64 local edits/edge'),
        ('recent_rewrite', 'generated', str(root / 'recent_rewrite'),
         git(root / 'recent_rewrite', 'rev-parse', 'HEAD').decode().strip(), 'file.txt',
         '48 revisions, 12000 lines, rewrite at rev 44'),
        ('zlib_deflate_512', 'real', str(zlib_repo), prefix[511], 'deflate.c',
         '512th commit of zlib initial linear prefix'),
        ('zlib_deflate_1244', 'real', str(zlib_repo), prefix[-1], 'deflate.c',
         f'{len(prefix)}th commit (end of zlib initial linear prefix)'),
        ('zlib_inflate_1244', 'real', str(zlib_repo), prefix[-1], 'inflate.c',
         f'{len(prefix)}th commit (end of zlib initial linear prefix)'),
        ('deep_persistent', 'generated', str(root / 'deep_persistent'),
         deep_persistent_rev, 'file.txt',
         '256 revisions, 16000 lines, 64 local edits/edge'),
        ('deep_rewrite', 'generated', str(root / 'deep_rewrite'),
         deep_rewrite_rev, 'file.txt',
         '256 revisions, 16000 lines, rewrite at rev 250'),
    ]

    workloads = []
    for name, kind, repo, rev, path, sel in specs:
        blob = git(repo, 'show', f'{rev}:{path}')
        hist_len = int(git(repo, 'rev-list', '--count', rev).decode().strip())
        workloads.append({
            'name': name,
            'kind': kind,
            'repo': repo,
            'revision': rev,
            'path': path,
            'selection': sel,
            'commits': hist_len,
            'head_lines': len(blob.splitlines()),
            'head_bytes': len(blob),
        })

    out_path = Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(workloads, indent=2) + '\n')
    print(f'Wrote {len(workloads)} workloads to {out_path}')
    for w in workloads:
        print(f"  {w['name']:20s} commits={w['commits']:4d} lines={w['head_lines']:5d} bytes={w['head_bytes']:7d}")


if __name__ == '__main__':
    main()
