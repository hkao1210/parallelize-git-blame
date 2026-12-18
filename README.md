<img src="assets/icon.svg" width="64" height="64" alt="">

# Pblame: speculative lookahead for `git blame`

A patch to Git v2.54.0 that adds `git blame --threads=<n>`. A lookahead on the
main thread runs ahead of blame's own commit walk, queues the diffs blame will
need, and worker threads compute them. The main loop then replays the results
in order, preserving stock Git’s line attribution for the blames it parallelizes.
Partial clones and paths that use an external text converter use stock blame. The commit walk, the
bookkeeping, the output code and every option are stock Git code. With
`--threads=1` (the default), the stock code path runs unchanged.

**What the paper is about:** how far ahead to speculate. Lookahead depth, not
thread count, decides whether the patch helps. The right depth depends on how
cheap one speculative step is (commit-graph and Bloom filter state, tree size)
and on how often the file changes. See **[docs/paper-focus.md](docs/paper-focus.md)**.

## Results so far

Apple M4 (4 performance + 6 efficiency cores), warm caches, medians of
interleaved runs, every output checked byte-for-byte against stock Git.
Details: [docs/git-blame-threads.md](docs/git-blame-threads.md).

**Lookahead depth decides the speedup** (git.git, 8 threads, ms):

| Depth | `diff.c` with Bloom filters | `read-cache.c` without commit-graph |
|---|---:|---:|
| stock Git | 660 | 1,144 |
| 8 | 513 (1.29×) | 1,102 (1.04×) |
| 16 | 481 (1.37×) | **1,100 (1.04×)** |
| 64 | 401 (1.65×) | 1,151 (0.99×) |
| 256 | **314 (2.10×)** | 1,212 (0.94×) |

With Bloom filters, a lookahead step is cheap, so deeper speculation keeps
paying off up to about 256. Without them, each step costs a full tree diff,
and a deep lookahead makes blame *slower* than stock. The patch therefore
uses depth 256 with Bloom filters and 16 without.

**Thread count saturates early.** At the best depth, 2–4 workers get nearly
all of the gain (1.75–1.78× on git.git with a commit-graph, 73–88% of the
xdiff-only Amdahl ceiling). The serial main thread becomes the bottleneck.

**Correctness:** 0 mismatches in 161 byte-for-byte blames across 23 git.git
files and 7 option sets. Git's own blame tests (`t8001`–`t8015`) pass forced
to 8 threads. ASan and TSan builds report nothing.

These depths were tuned on git.git. The paper's evaluation runs on three
other repositories (Linux, llvm-project, SQLite); see
[docs/evaluation.md](docs/evaluation.md). Those runs finished on 2026-12-01;
results and figures are in `results/eval/`.

## Documentation

| Document | What it covers |
|---|---|
| [docs/paper-focus.md](docs/paper-focus.md) | Thesis, contributions, non-claims, research questions, the figures the paper needs |
| [docs/git-blame-threads.md](docs/git-blame-threads.md) | The patch: design, how it evolved, depth tuning, correctness evidence |
| [docs/evaluation.md](docs/evaluation.md) | Evaluation repositories, conditions, workloads, how to run, status |
| [docs/git-blame-parallelism.md](docs/git-blame-parallelism.md) | Motivation: profile of stock `git blame`, which steps can be parallelized, Amdahl ceilings |
| [docs/adaptive-depth.md](docs/adaptive-depth.md) | Parked work-in-progress: an adaptive lookahead depth (not in the paper) |
| [docs/limitations.md](docs/limitations.md) | What the current evidence does and does not show |
| [docs/novelty-review.md](docs/novelty-review.md) | Prior art (including the 2019 proposal to thread blame) |
| [docs/archive/](docs/archive/README.md) | Earlier phase: a standalone parallel blame engine (Python reference, C11 engine v2/v3). Background only. |

The paper source is in `paper/` (NTU PP-MiniConf 2026).

## Repository map

- **`results/git-threads/git-blame-threads.patch`**: the patch (against Git v2.54.0). Raw benchmark data and equivalence sweeps sit next to it.
- **`results/git-profile/`**: phase-timer patch and profiles of stock blame, behind `docs/git-blame-parallelism.md`.
- **`results/eval/`**: pinned evaluation repositories (`repos.json`), selected workloads and the matrix file.
- **`bench/`**, current direction:
  - `setup_eval_repos.py`: clone, pin and describe the evaluation repositories; select workloads; write the matrix.
  - `run_eval.py`: the paper's evaluation (depth sweep, thread scaling, depth × threads grid) in every condition; resumable.
  - `eval_figures.py`: CSV tables and paper figures from `run_eval.py`'s results.
  - `select_workloads.py`: hot files plus a size-stratified random sample from one repository.
  - `run_matrix.py`: run `git_blame_threads.py` over every repository in each commit-graph state (none / plain / Bloom).
  - `git_blame_threads.py`: stock vs. patched, interleaved, over thread counts and lookahead depths (`--depths`); byte-for-byte check; wall time, peak RSS and prefetch counters.
  - `git_blame_lookahead_depth.py`: the older depth sweep behind the git.git depth table (no output check or counters).
  - `git_blame_equivalence.sh`: byte-for-byte sweep across files and option sets.
  - `git_blame_profile.py`, `git_blame_amdahl.py`: phase profile of stock blame and Amdahl ceilings.
- **`native/`, `src/`, `tests/`** and the remaining `bench/` scripts belong to the standalone engine; see [docs/archive/](docs/archive/README.md).

## Hardware and environment

The main experiments used an Apple M4 (4 performance and 6 efficiency cores,
16 GB RAM), macOS 26.6 and Apple Clang 21.0 with warm caches. The SQLite
comparison used four physical Intel Xeon 8352V cores (eight logical CPUs)
and GCC 15.2. Both used Git v2.54.0. See [evaluation details](docs/evaluation.md)
for pinned repositories and [benchmark dependencies](bench/requirements.txt)
for the Python analysis tools.

## Build and run

From the root of a clone, use a POSIX shell with Git, make, patch, a C
compiler, pthreads and zlib development headers. The build downloads Git
v2.54.0 and builds both stock Git and the patched binary. The smoke test
compares their porcelain output on this repository's README at HEAD.

```sh
./bench/build_git.sh
./bench/run_blame.sh
```

For another repository, pass a fresh build directory, a repository and a
tracked path relative to its root. The scripts leave existing builds intact.

```sh
JOBS=8 ./bench/build_git.sh /tmp/pblame-build
./bench/run_blame.sh /tmp/pblame-build /path/to/repo path/to/file.c
```

To see the attribution directly after the default build, run
`.bench-workloads/build/git-par/git blame --threads=4 HEAD -- README.md`.

Tuning knobs for experiments: `GIT_TEST_BLAME_LOOKAHEAD` (depth),
`GIT_TEST_BLAME_THREADS` (default thread count, used to run Git's test suite
multithreaded) and `GIT_TRACE_BLAME_PREFETCH=1` (prints hit/wait/miss/dead
counters to stderr).

Benchmarks: see [docs/evaluation.md](docs/evaluation.md) for the evaluation
and [docs/git-blame-threads.md](docs/git-blame-threads.md#reproduce) for the
git.git runs. All runs ignore global and system Git config
(`GIT_CONFIG_NOSYSTEM=1`, `GIT_CONFIG_GLOBAL=/dev/null`,
`core.attributesFile=/dev/null`).
