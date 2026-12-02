# Evaluation plan and status (2026-12-01)

> **Rerun complete (2026-12-01 20:29; SQLite/Linux 16:51-18:03, llvm-project 18:05-20:29, all with Low Power Mode off).** The first full run (now in
> `results/eval-v1/`) used a patch whose lookahead frontier popped the
> *oldest* found commit first (`compare_commits_by_reverse_commit_date`, the
> `--reverse` order) instead of the newest, as the design and the main loop
> do. On linear histories this does not matter (llvm-project: no misses); on
> merge histories the lookahead dived down old branches and left newer
> commits for the main loop to diff inline (SQLite: 11% of needed diffs at
> depth 1024; Linux: 3%). The fixed patch (`results/git-threads/git-blame-threads.patch`)
> passes Git's t8* and t4211 blame tests with 4 threads at depths 1, 4 and 256,
> and `bench/git_blame_equivalence.sh` (161/161). Quick checks: SQLite hot
> files 1.7× -> 2.4×, no inline diffs, 3-10× fewer dead origins. All numbers
> below and in the paper are from v1 until the rerun finishes; the default
> depth rule is being rechecked on git.git first (`results/tune/v1-fixed.log`).
> llvm-project is not rerun: on all 17 of its workloads at depths 16 and 1024
> the old and fixed builds queue the same diffs, take the same lookahead steps
> and mark the same origins dead (its 5 merges never put two origins in the
> frontier), so its v1 rows were first copied into `results/eval/`. Only SQLite and
> Linux are rerun (about 2.3 h).
>
> **Low Power Mode (found 2026-12-01 18:05).** The whole v1 run (03:17-08:06)
> and the git.git profile behind the paper's Table 1 (`results/git-profile/`,
> 2026-11-29) ran on AC power but with Low Power Mode on: their stock times are
> 1.8-2.5x the times measured with it off (SQLite/Linux v1 vs rerun: median
> 2.0-2.2x; git.git `diff.c` with Bloom filters: 646 ms vs 327 ms). So
> llvm-project is rerun after all (`results/eval/rerun2.log`), and the git.git
> profile is rerun on the tune clone (`results/git-profile/profile_gitgit_{none,bloom}.json`;
> the old files are in `results/git-profile/v1-lowpower/`). `on_ac.sh` now
> refuses to run with Low Power Mode on.
>
> **The bound is an overlap bound, not Amdahl's fork-join bound.** Workers diff
> while the main thread walks, so with xdiff share p and n workers the speedup
> ceiling is min(1/(1-p), n+1), not 1/((1-p)+p/n). The fork-join formula was
> exceeded by measured speedups (SQLite `expr.c` with Bloom filters: 2.01x with
> 2 workers against a fork-join bound of 1.68x), which is how this was noticed.
> `bounds.csv` reports both.
> **Default depth rule, fixed before seeing the re-tune (2026-12-01 16:45).**
> On git.git only (`results/tune/v1-fixed/`), for fixed depths 16, 64, 256
> and 1024 in each commit-graph state, take the hot-file and random-file
> geometric-mean speedups. Choose the single depth that maximizes the minimum
> hot-file speedup over the three states, among depths whose random-file
> speedup is at least 0.97 in every state. Keep a per-state rule only if it
> beats that single depth by more than 3% on hot files in some state.
> Timing runs go through `.bench-workloads-eval/on_ac.sh`, which runs only on
> AC power and pauses on battery.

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
| Worker sweep (`run_eval.py --phases workers`, `--threads 1,2:1,2,4,8`) | Done on 2026-12-02, 01:32 to 03:11, all 9 conditions: `results/eval/workers/`, `workers.csv`, `fig_workers` (paper Figure 4). With every phase counted, 1,537 distinct configurations were verified byte-for-byte; none differed. |
| Option sweep on evaluation repos (`bench/equivalence_eval.py`) | Done: 686 blames, 0 mismatches. Skipped 4 llvm-project workload/state pairs whose stock blame takes over 5 s. |

### Worker sweep notes (2026-12-02)

- The first worker sweep (01:32 to 03:11) used a `bin/pblame` built with
  `make all`, without the usual `NO_GETTEXT=1 ... CFLAGS="-O2 -g"` flags, so it
  linked gettext and libcurl. Its results are in `results/eval/workers-gettext/`.
  The sweep was rerun from 09:40 to 11:20 with a build whose
  `git version --build-options` matches stock (`results/eval/workers/`,
  `results/eval/critique2.log`). The two runs agree within 2.5% on every
  hot-file geometric mean. The paper uses the rerun.
- One worker (`2:1`) is weak on hot files: 1.02 to 1.22x, and 1.04x on Linux
  with Bloom filters. The main thread waits on 29 to 65% of needed diffs, and
  almost never takes a queued diff itself. Two workers reach at least 63% of
  the 4-worker gain. Going from 4 to 8 workers changes speedups by -0.5% to
  +2.5% in this sweep, and by up to +6% in the grid.
- CPU time at 4 workers is 1.03 to 1.45x stock on hot files and 1.00 to 1.12x
  on random files. At 8 workers it is up to 1.64x.
- `llvm/test/MC/Disassembler/AMDGPU/gfx10_vop2.txt` with Bloom filters runs
  about 1.2x faster with every patched build, at any thread count including
  1, with the same Bloom filter queries. This is not caused by the patch's
  parallelism. Without this file, llvm-project's random files with Bloom
  filters run at 0.945x, not 0.963x.
- The same condition's geometric mean differs by at most 3% between runs
  (depth, grid, workers, threads), with one exception: Linux hot files with
  Bloom filters in the grid differ by 6% (5% before the rerun).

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
