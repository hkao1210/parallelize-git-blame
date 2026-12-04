# Multithreaded `git blame` inside Git itself (2026-11-30)

A patch to Git v2.54.0 (`results/git-threads/git-blame-threads.patch`) that
adds `git blame --threads=<n>`. It moves only the diffs (step 9 in
[git-blame-parallelism.md](git-blame-parallelism.md)) onto worker threads.
The commit walk, blame bookkeeping, output and every option are stock Git
code. With `--threads=1` (the default) the stock code path runs unchanged.
This answers "should `git blame` be multithreaded?" without the confound of a
different engine: the baseline is the same binary.

This is the system the paper is about. The lookahead-depth table below is
its central result; see [paper-focus.md](paper-focus.md). All numbers here
are from git.git, where the depths were tuned. The evaluation on other
repositories is described in [evaluation.md](evaluation.md).

## Answer

**Yes, but only for long histories in repositories with a commit-graph, and
the gain is modest.** Measured with 8 threads on Apple M4:

| Workload | Stock | `--threads=8` | Speedup | Ceiling (xdiff only) |
|---|---:|---:|---:|---:|
| git.git `diff.c`, commit-graph | 655 ms | 368 ms | **1.78×** | 2.43× |
| git.git `sequencer.c`, commit-graph | 544 ms | 311 ms | **1.75×** | 2.11× |
| git.git `read-cache.c`, commit-graph | 381 ms | 303 ms | 1.26× | 1.43× |
| git.git `diff.c`, no commit-graph | 1,228 ms | 1,006 ms | 1.22× | 1.52× |
| git.git `sequencer.c`, no commit-graph | 1,087 ms | 960 ms | 1.13× | 1.37× |
| git.git `read-cache.c`, no commit-graph | 1,164 ms | 1,114 ms | 1.04× | 1.12× |
| zlib `zlib.h`, full history, commit-graph | 44.8 ms | 25.9 ms | 1.73× | — |
| zlib `deflate.c`, full history, no commit-graph | 47.1 ms | 34.5 ms | 1.37× | — |
| zlib `deflate.c`, 128-commit linear | 19.4 ms | 14.5 ms | 1.33× | — |
| generated `recent_rewrite`, 48 commits | 23.1 ms | 22.5 ms | 1.03× | — |

Medians of 5–15 interleaved runs (`bench/git_blame_threads.py`; raw data in
`results/git-threads/`). The ceiling is Amdahl's law for parallelizing only
xdiff, using the phase profile in `results/git-profile/`. Where the patch
helps, it reaches 73–88% of that ceiling. The commit-graph rows are from the
first session; a rerun of the same code in a later session measured 1.86–2.14×
for `diff.c` and 1.82–1.92× for `sequencer.c` (`gitgit_cg_rerun.json`), so
expect ±15% between sessions on this laptop. Within a session, all
configurations are interleaved, so the comparisons hold.

- **It never changes output.** Byte-identical to stock in every run below.
- **One thread costs nothing:** 0.98–1.04× of stock everywhere, within noise.
- **Two workers already get almost all of the gain.** The rest of the work
  (the commit walk, blob reads, bookkeeping) is serial on the main thread,
  which becomes the bottleneck. Extra workers on this machine also land on
  its slower efficiency cores.
- **No workload is slower than stock any more.** Without a commit-graph,
  each lookahead step on a branch the main loop never visits costs a full
  tree diff. At the original depth of 256, `read-cache.c` ran 22% more tree
  diffs than stock, which made it 8% slower. Without Bloom filters, the
  lookahead now stays 16 origins ahead. That gives back a little on `diff.c`
  (1.26× → 1.22×) and makes `read-cache.c` 1.04×.
- **Short blames:** a few ms of gain.

## Design

Everything runs inside the stock `assign_blame()` loop:

1. **Lookahead on the main thread.** At the start of each `pass_blame()`, a
   lookahead runs ahead of the main loop in the same order (newest commit
   first), up to 256 origins ahead (16 when the repository has no
   changed-path Bloom filters; see below). For each origin it looks up the parents
   with the same `find_origin()` the main loop would call later, mirroring
   `pass_blame()`'s parent loop exactly: a parent with an identical blob takes
   the whole blame and later parents are skipped. So it creates the same
   origins, only earlier, and the main loop reuses them. Both file versions
   are loaded with the stock `fill_origin_blob()` and the diff is queued.
2. **Workers run only `diff_hunks()`** (xdiff), collecting hunks into a list.
   xdiff touches no shared state.
3. **Replay in order.** `pass_blame_to_parent()` looks up the precomputed
   hunks for (parent blob, target blob, path). It replays them through the
   unchanged `blame_chunk_cb()`, exactly as `xdi_diff()` would have emitted
   them. A queued job is run inline; a missing or cancelled one falls back to
   the stock inline diff. Diffs the main loop needs immediately are never
   queued, because waiting for a worker that just started would be slower.
4. **Liveness.** A lookahead origin is dead once every child it was found
   through has been processed without passing it any lines. Dead origins give
   back their lookahead budget and drop blobs only the lookahead loaded.
   Without this, merge-heavy histories (most git.git merges send all lines one
   way) fill the budget with branches the main loop never visits.
5. **Buffer safety.** Origins whose buffers a queued or running job reads are
   pinned. Every place stock Git frees or moves a buffer (`drop_origin_blob`,
   the last `blame_origin_decref`, `pass_whole_blame`'s steal) first cancels
   queued jobs using it and waits for running ones. Lookahead keeps one
   reference to each origin it touches until the loop ends, so no queue ever
   holds a freed origin.
6. **Read accounting.** A blob loaded by the lookahead is counted in
   `--show-stats` at the point stock Git would have read it.

Off (stock path) for `-M`/`-C`, `--reverse`, `--ignore-rev`, and builds
without pthreads. Partial clones take the stock path to avoid speculative fetches.
An external text converter on the starting path, or the default diff driver,
also selects stock blame when conversion is enabled. Lookahead stops if a rename
leads to a converted path. The working-tree pseudo-commit is always diffed inline.
Trace2's Bloom-filter query counters include speculative lookups.

Tuning knobs for experiments: `GIT_TEST_BLAME_THREADS` (default thread count,
so Git's own test suite can be forced multithreaded),
`GIT_TEST_BLAME_LOOKAHEAD` (lookahead budget), and `GIT_TRACE_BLAME_PREFETCH=1`
(prints hit/wait/miss counters).

## How it got here

| Version | Lookahead | git.git `diff.c` (commit-graph), best |
|---|---|---:|
| 1 | first parent, diffs queued from step 0 | 1.03× at 2 threads; 0.73× at 8 |
| 2 | first parent, current diff kept inline | 1.05× (more threads still slower) |
| 3 | + O(1) hold/release (the held list was scanned linearly: quadratic) | 1.31× |
| 4 | + all parents, mirroring stock's parent loop (missed diffs 516 → 180) | 1.44× |
| 5 | date-ordered walk restarted from each commit | 1.50× (walk cost grows with depth) |
| 6 | persistent frontier, dead branches detected by date | budget clogged; only 355 of ~1,700 diffs prefetched |
| 7 | persistent frontier + child-count liveness, budget 256 | **1.78×** |
| 8 | budget 16 without Bloom filters (no-commit-graph `read-cache.c`: 0.92× → 1.04×) | unchanged |

The key lessons: the lookahead must follow the main loop's real order and
know which branches are dead, and a commit-count budget is much smaller than
it looks (only ~7% of the commits blame visits change the file).

Lookahead depth, `--threads=8`, medians of 5 (`GIT_TEST_BLAME_LOOKAHEAD`):

| Depth | `read-cache.c` CG | `diff.c` CG | `sequencer.c` CG | `read-cache.c` no CG | `diff.c` no CG | `sequencer.c` no CG |
|---|---:|---:|---:|---:|---:|---:|
| stock path | 419 | 660 | 532 | 1,144 | 1,234 | 1,087 |
| 8 | 423 | 513 | 425 | 1,102 | 1,038 | 971 |
| 16 | 349 | 481 | 396 | **1,100** | 1,012 | 956 |
| 64 | 334 | 401 | 325 | 1,151 | 1,008 | 961 |
| 256 | **322** | **314** | **276** | 1,212 | 962 | 936 |
| 1024 | 324 | 306 | 292 | — | — | — |

With Bloom filters, a deeper lookahead keeps paying up to 256, then levels
off. Without them, depth 16 is the only setting that beats stock on all three
files.

## Correctness evidence

- **Byte-for-byte sweep** (`bench/git_blame_equivalence.sh`): 161 blames
  across 23 git.git files, including files with renames and merges, and 7
  option sets: default format, `--line-porcelain`, `-w`,
  `--diff-algorithm=histogram`, `-L`, `--first-parent`, and `--root` with a
  revision range. 0 mismatches at 8 threads, both with the commit-graph (depth
  256, `results/git-threads/equivalence.txt`) and without it (depth 16,
  `equivalence_nocg.txt`).
- **Every benchmark configuration** is checked byte-for-byte before timing.
- **Git's own blame tests** (`t8001`–`t8015`, 15 scripts) pass both as built
  and forced to 8 threads with a lookahead budget of 4. That run covers 282
  blame invocations through the pipeline, 178 of which prefetched diffs.
- **AddressSanitizer and ThreadSanitizer** builds: 24 runs (4 files including
  a renamed one and an `-L` range, budgets 1, 3 and 256, 8 threads), no
  reports, identical output.
- **The build without pthreads** compiles and takes the stock path.

## Limits and next steps

- **The serial main thread is now the bottleneck:** tree diffs, blob reads,
  bookkeeping. Next, by expected value:
  1. Threaded blob reads using Git's object-read lock (as `git grep` does),
     moving about 6% of the time off the main thread.
  2. Run `find_origin()` for upcoming commits on workers. That's the 4–5×
     ceiling, but it needs Git's diff machinery (global `diff_queued_diff`)
     made thread-safe.
- **Not covered:** `-M`/`-C` (many independent extra diffs; likely
  parallelizes well) and `--ignore-rev`.
- **Coverage:** one machine (4 performance + 6 efficiency cores), warm caches,
  two real repositories (git.git for tuning, zlib). Thread count beyond 2–4
  shows no gain here; a machine with more fast cores may differ. The
  three-repository evaluation (Linux, llvm-project, SQLite) is in
  [evaluation.md](evaluation.md).

## Reproduce

```sh
git clone --depth 1 --branch v2.54.0 https://github.com/git/git.git git-src
cp -R git-src git-par && patch -d git-par -p1 < results/git-threads/git-blame-threads.patch
make -C git-src -j10 NO_GETTEXT=1 NO_OPENSSL=1 NO_CURL=1 NO_EXPAT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 CFLAGS="-O2 -g" git
make -C git-par -j10 NO_GETTEXT=1 NO_OPENSSL=1 NO_CURL=1 NO_EXPAT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 CFLAGS="-O2 -g" git
git clone https://github.com/git/git.git gitrepo   # results used HEAD acba8bf975
git -C gitrepo commit-graph write --reachable --changed-paths
python3 -m bench.git_blame_threads WORKLOADS.json git-src/git git-par/git out.json --repeats 7
bench/git_blame_equivalence.sh git-src/git git-par/git gitrepo 8
(cd git-par/t && GIT_TEST_BLAME_THREADS=8 ./t8002-blame.sh)
python3 -m bench.git_blame_lookahead_depth WORKLOADS.json git-par/git   # depth table
```

The workload files in `results/git-threads/` and `results/git-profile/` point
at a temporary directory; edit their `repo` paths for a new machine.
