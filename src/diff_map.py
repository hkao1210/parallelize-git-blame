"""Extract unchanged line correspondence from zero-context diff hunks.

Default backend: Git's xdiff in-process (src/xdiff.py). PARALLEL_BLAME_DIFF=git
selects the original one-`git diff`-process-per-edge backend for comparison.
"""
import os
import re
from time import perf_counter
from .history import git, line_count
from .provenance import Origin

BACKEND = os.environ.get('PARALLEL_BLAME_DIFF', 'xdiff')
if BACKEND not in ('xdiff', 'git'):
    raise ValueError('PARALLEL_BLAME_DIFF must be xdiff or git')

HUNK = re.compile(rb'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@', re.M)

def git_hunks(repo, parent, commit, path):
    patch = git(repo, 'diff', '--no-ext-diff', '--no-textconv', '--no-renames',
                '--diff-algorithm=myers', '--indent-heuristic', '--no-color',
                '--unified=0', '--inter-hunk-context=0', parent, commit, '--', path)
    result = []
    for match in HUNK.finditer(patch):
        a, ac, b, bc = match.groups()
        ac, bc = int(ac) if ac is not None else 1, int(bc) if bc is not None else 1
        result.append((int(a) - bool(ac), ac, int(b) - bool(bc), bc))
    return result, len(patch)

def edge(repo, parent, commit, path, old_blob, new_blob, stats=None):
    start = perf_counter()
    if BACKEND == 'git':
        hunks, patch_bytes = git_hunks(repo, parent, commit, path)
    else:
        from .xdiff import hunks as xdiff_hunks
        hunks, patch_bytes = xdiff_hunks(old_blob, new_blob), 0
    after_diff = perf_counter()
    mapping = []
    old_pos = new_pos = 0
    for a, ac, b, bc in hunks:
        assert a - old_pos == b - new_pos
        mapping.extend(range(old_pos, a))
        mapping.extend(Origin(commit, i + 1) for i in range(b, b + bc))
        old_pos, new_pos = a + ac, b + bc
    mapping.extend(range(old_pos, line_count(old_blob)))
    assert len(mapping) == line_count(new_blob)
    result = tuple(mapping)
    if stats is not None:
        stats.update(diff_seconds=after_diff-start, summary_seconds=perf_counter()-after_diff,
                     diff_input_bytes=len(old_blob)+len(new_blob), patch_bytes=patch_bytes)
    return result
