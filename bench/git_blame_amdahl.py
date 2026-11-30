"""Amdahl's-law ceilings from bench.git_blame_profile output.

'Diffs + blobs' parallelizes xdiff (excluding the serial blame_chunk_cb
bookkeeping inside it) and blob reads. '+ walk' also parallelizes per-commit
tree diffs (find_origin) and commit parsing, which needs speculative lookahead.

    python3 -m bench.git_blame_amdahl PROFILE.json [PROFILE.json ...]
"""
import json
import sys

def bound(wall, parallel, threads=None):
    return wall / (wall - parallel + (parallel / threads if threads else 0))

def main():
    print(f"{'workload':24} {'wall':>7} {'xdiff':>6} {'blob':>5} {'walk':>6} {'output':>6} {'other':>6} | "
          f"{'par%':>5} {'8thr':>5} {'inf':>5} | {'+walk%':>6} {'8thr':>5} {'inf':>5}")
    for path in sys.argv[1:]:
        for r in json.load(open(path)):
            wall = r['wall_stock']
            xdiff = r['diff_hunks_total'] - r['blame_chunk_cb']
            blob = r['blob_read']
            walk = r['find_origin'] + r['parse_commit']
            out = r['output']
            other = wall - xdiff - blob - walk - out
            p1, p2 = xdiff + blob, xdiff + blob + walk
            print(f"{r['workload']:24} {wall:7.1f} {xdiff:6.1f} {blob:5.1f} {walk:6.1f} {out:6.1f} {other:6.1f} | "
                  f"{100*p1/wall:4.0f}% {bound(wall,p1,8):4.2f}x {bound(wall,p1):4.2f}x | "
                  f"{100*p2/wall:5.0f}% {bound(wall,p2,8):4.2f}x {bound(wall,p2):4.2f}x")

if __name__ == '__main__':
    main()
