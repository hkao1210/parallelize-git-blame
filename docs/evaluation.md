# Evaluation plan and status (2026-12-01)

How the paper's claims will be tested. The thesis and research questions are
in [paper-focus.md](paper-focus.md). The design under test is in
[git-blame-threads.md](git-blame-threads.md).

## Repositories

git.git is the **development repository**. The lookahead depths (256 with
Bloom filters, 16 without) were tuned on it, so it is reported as where the
design was tuned, not as evaluation evidence.

The **evaluation repositories** were chosen so that each stresses a different
part of the lookahead. Three properties decide how well speculation works:

- **Merge structure.** In merge-heavy histories, the lookahead can spend its
  budget on branches the main loop never visits. Liveness tracking exists to
  handle this.
- **Tree size.** Without Bloom filters, each lookahead step costs a full tree
  diff, so a big tree makes speculation expensive.
- **How often the file changes.** Only commits that change the file produce
  a diff for a worker. The budget is counted in commits, so files that change
  rarely turn a deep budget into few queued diffs.

| Repo | Merges | Tree | File changes | Role |
|---|---|---|---|---|
| Linux | Very heavy | Large | Sparse | Worst case: dead-branch speculation and the steepest no-Bloom penalty |
| llvm-project | None (linear) | Very large | Very sparse | Isolates the cost of walking commits that don't touch the file |
| SQLite | Some (from Fossil branches) | Small | Dense | Best case: diff-heavy with cheap lookahead steps. Should approach the xdiff ceiling. |

Measured shape at the pinned revisions (`results/eval/repos.json`):

| Repo | Revision | Commits | Merges | Tree files | Pack |
|---|---|---:|---:|---:|---:|
| SQLite | `7177fbb756` (2026-11-30) | 33,452 | 2,437 (7.3%) | 2,327 | 317 MiB |
| llvm-project | pending | | | | |
| Linux | pending | | | | |

## Conditions

Each repository runs in three commit-graph states, set by
`bench/run_matrix.py` before each run:

- **none**: no commit-graph file, as in a fresh clone.
- **plain**: commit-graph without changed-path Bloom filters, which is what
  `git gc` writes.
- **Bloom**: commit-graph with changed-path Bloom filters (`--changed-paths`).

That gives 9 conditions: 3 repositories × 3 states.

## Workloads

Per repository, `bench/select_workloads.py` picks:

- **5 hot files:** the most-changed files of at least 16 KiB among the last
  20,000 commits. This is the best case for threaded diffs.
- **12 random files:** 3 from each size bucket (1–4, 4–16, 16–64, ≥64 KiB),
  with a fixed seed. This makes typical files part of the result, not only
  the best case.

Each workload records its size, line count and the number of commits that
change it. Selection is done before any timing and nothing is dropped
afterwards. SQLite's hot files are `sqliteInt.h`, `select.c`, `expr.c`,
`where.c` and `vdbe.c`, each changed by 1,500–2,800 commits.

## Measurements

`bench/git_blame_threads.py`, for every workload:

1. Every patched configuration's output is compared byte-for-byte with stock
   Git first. Any difference aborts the run.
2. Stock Git and the patched build at each thread count run interleaved in a
   shuffled order each round. Comparisons are therefore made within one
   session (between sessions this laptop varies by about ±15%).
3. Recorded per configuration: median and minimum wall time, peak resident
   memory of the git process, and the prefetch counters (submitted, hit,
   waited, stolen, missed, depth, lookahead steps, new origins, dead origins).
4. With `--budget SECONDS`, slow workloads get fewer repeats (at least
   `--min-repeats`). Linux and llvm-project without a commit-graph can take
   tens of seconds per blame.

## How to run

The whole evaluation is one resumable command, then one for the figures:

```sh
caffeinate -i python3 -m bench.run_eval      # depth, threads, grid; SQLite first
.venv/bin/python -m bench.eval_figures       # CSV tables + PDF/PNG figures
```

`bench/run_eval.py` sets each commit-graph state once per repository and runs
every phase in it: depth sweep (4 threads; depths 8, 16, 64, 256, 1024 and
default), thread scaling (1, 2, 4, 8 at the default depth) and the depth ×
threads grid (hot files only, on SQLite with Bloom filters and Linux without
a commit-graph). Results go to `results/eval/{depth,threads,grid}/`, finished
files are skipped, and progress is logged to `results/eval/run.log`. It uses
the binaries in `.bench-workloads-eval/bin/{stock,pblame}/git`, copies of
Git v2.54.0 built with `-O2 -g`, without and with the patch.

`bench/eval_figures.py` writes `results/eval/figures/`: `runs.csv` (every
row), `repos.csv`, `depth.csv`, `conditions.csv` (default vs. best depth per
condition, for all, hot and random files), `mechanism.csv`, `threads.csv`,
`grid.csv`, and `fig_depth`, `fig_mechanism`, `fig_threads` and
`fig_heatmap` as PDF (for the paper: 7 in wide, 8 pt text, embedded fonts)
and PNG. Speedups are geometric means over workloads of stock median /
configuration median. The paper includes copies as
`paper/figures/eval_{depth,mechanism,threads,heatmap}.pdf`; after rerunning
`eval_figures.py`, copy them again
(`for f in depth mechanism threads heatmap; do cp results/eval/figures/fig_$f.pdf paper/figures/eval_$f.pdf; done`).

The individual steps, for running parts by hand:

```sh
# 1. Clone, pin, describe, select workloads, write results/eval/matrix.json.
#    Full-history bare clones go to .bench-workloads-eval/ (gitignored, several GB).
python3 -m bench.setup_eval_repos

# 2. Main result: depth sweep at a fixed thread count, in all 9 conditions
#    (stock and patched builds: see README).
python3 -m bench.run_matrix results/eval/matrix.json git-src/git git-par/git results/eval/depth \
    -- --threads 4 --depths 8,16,64,256,1024,default --repeats 7 --budget 30

# 3. Thread scaling at the patch's default depth, in all 9 conditions.
python3 -m bench.run_matrix results/eval/matrix.json git-src/git git-par/git results/eval/threads \
    -- --threads 1,2,4,8 --repeats 7 --budget 30

# 4. Depth x threads heatmap: one condition only (here SQLite with Bloom filters).
python3 -m bench.run_matrix results/eval/matrix.json git-src/git git-par/git results/eval/grid \
    --states bloom -- --threads 1,2,4,8 --depths 8,16,64,256,1024 --repeats 7 --budget 30
```

`--depths` sets `GIT_TEST_BLAME_LOOKAHEAD` for each configuration; `default`
leaves the patch's own choice (256 with Bloom filters, 16 without). Each
thread count above 1 runs at every depth. `--threads=1` is the stock code path,
so it runs once. Each JSON row records the requested `depth` (null for
default), and its `counters` record the depth the patch actually used.

Keep the grid off the full matrix: 17 workloads × (1 stock + 1 + 3 × 5)
configurations × 7 repeats takes hours per condition when one blame takes
seconds, as on Linux and llvm-project without a commit-graph. In step 4,
`run_matrix.py` runs every repository; pass a matrix file holding only the
one you want.

The pinned revisions in `results/eval/repos.json` are reused on reruns, so a
fresh machine benchmarks the same history.

## Status

| Step | Status |
|---|---|
| SQLite, llvm-project, Linux cloned, pinned, 17 workloads each | Done. Linux came from kernel.org's clone bundle plus a fetch from GitHub, because a direct clone dropped. |
| Evaluation run (`run_eval.py`) | Done on 2026-12-01, 03:17 to 09:54, all 9 conditions and both grids. 1,477 configurations verified byte-for-byte; none differed. |
| Figures and tables (`eval_figures.py`) | Done: `results/eval/figures/` |

### Headline results (4 threads, geometric mean over the five hot files)

| Repository | No commit-graph: default / best depth | Plain commit-graph | Bloom filters |
|---|---|---|---|
| Linux | 1.40× / 1.49× (256) | 1.48× / 1.67× (256) | 1.78× / 1.83× (1024) |
| llvm-project | 1.06× / 1.17× (256) | 1.07× / 1.21× (256) | 1.32× / 1.33× (1024) |
| SQLite | 1.33× / 1.38× (1024) | 1.36× / 1.49× (1024) | 1.63× / 1.69× (1024) |

Random files: 0.97× to 1.06×. The worst is llvm-project with Bloom filters,
0.97×: the lookahead's per-commit bookkeeping on files that rarely change in a
long linear history. Best single blame: Linux `kernel/sched/ext/ext.c`, Bloom
filters, depth 1024, 2.43×. Peak memory at 4 threads and the default depth is
1.06× stock Git on average (at most 1.24×).

Findings to carry into the paper:
- Without Bloom filters, the default depth of 16 is too shallow in every
  repository: depth 256 beats it on hot files by 7 to 13 percentage points.
- With Bloom filters, the default of 256 is within 1 to 4% of the best depth.
- Thread count beyond 2 to 4 adds almost nothing at any depth (both grids).
- Linux without a commit-graph peaks at depth 64 to 256 and falls at 1024;
  SQLite with Bloom filters keeps rising to 1024.
- Merge cost appears per file: `include/linux/bpf_verifier.h` runs at
  0.86× to 0.96× with 15,000 to 21,000 dead origins.
- "Queued diffs never used" is a lower bound: one job can serve several steps.

## Tooling notes

- The depth sweep uses `git_blame_threads.py --depths`, not the older
  `git_blame_lookahead_depth.py`. The older script made the git.git depth
  table in [git-blame-threads.md](git-blame-threads.md). It does not set the
  commit-graph state, check output, interleave configurations or record
  counters.
