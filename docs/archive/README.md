# Archive: the standalone parallel blame engine (2026-11-17 to 11-29)

> **Not the paper's subject.** These documents describe the project's first
> phase: a separate parallel blame engine built from scratch. The paper is
> about the `git blame --threads` patch to stock Git; see
> [../paper-focus.md](../paper-focus.md). Keep these for background and
> motivation. Don't cite them as the paper's results.

## Why it was set aside

The engine (`native/pb_blame`) beats `git blame` by 1.5–11× on its
workloads, but it is a different program with a narrower scope:

- **Linear histories only.** No merges, renames, `.gitattributes`, ignored
  revisions or `-M`/`-C`. Unsupported input exits with code 2. Most files in
  real repositories are outside this scope.
- **Its baseline is not like-for-like.** It skips work stock Git must do and
  reimplements the object store. A speedup over stock Git therefore mixes
  parallelism with a different implementation, so it can't answer "should
  `git blame` be multithreaded?".
- **Its workloads are small.** zlib up to 1,244 commits plus generated
  histories. That is not a large-repository study.

The `--threads` patch answers the question directly: the same Git binary,
every option kept, and stock Git as the baseline. What the engine phase
contributed carries over: the speculative-window idea, the experience that
process and object-store overhead dominate, and the strict oracle-testing
discipline.

## Timeline

| Phase | Date | What happened | Document |
|---|---|---|---|
| v0 | 11-17 | Python reference, exact against `git blame` on 111 histories | [experiment-log.md](experiment-log.md), [correctness-report.md](correctness-report.md), [semantics.md](semantics.md) |
| v0 | 11-18 | Benchmark: 15–92× slower than native. PIVOT | [day3_decision.md](day3_decision.md), [profiling-observations.md](profiling-observations.md), [benchmark-method.md](benchmark-method.md) |
| v1 | 11-29 | In-process xdiff via ctypes: 1.3–4.4× slower than native | [optimization-results.md](optimization-results.md) |
| v2/v3 | 11-29 | Standalone C11 engine with its own `.git` reader: 2.1–11.4× faster on its workloads | [v2-v3-results.md](v2-v3-results.md) |
| — | 11-18 | Limitations as of the v0 phase | [limitations-standalone.md](limitations-standalone.md) |

The prior-art review from this phase is still current and lives at
[../novelty-review.md](../novelty-review.md).

## v3 results (summary)

Apple M4, 15 interleaved runs with stdout discarded, 0 mismatches against
`git blame --line-porcelain`. Full tables: [v2-v3-results.md](v2-v3-results.md).

| Workload | Native `--line-porcelain` | v3 best | Equal-output `--porcelain` |
|---|---:|---:|---:|
| zlib `deflate.c`, 128 commits | 16.6 ms | 3.02× | 1.87× |
| zlib `deflate.c`, 1,244 commits | 30.9 ms | 2.23× | 1.54× |
| generated, 48 commits, 12k lines (`persistent`) | 46.8 ms | 7.42× | 2.22× |
| generated, 256 commits, 16k lines (`deep_rewrite`) | 61.7 ms | 11.43× | 2.38× |

## Code

- `native/`: the C11 engine. `pb_blame.c` (CLI, window scheduler, parallel
  xdiff and interval reduction), `pb_intervals.*` (run-length interval
  summaries and their composition), `pb_pool.h` (thread pool),
  `pb_git_native.c` (in-process packfile and loose-object reader),
  `pb_git_subproc.c` (fallback through `git cat-file --batch`), `pb_xdiff.*`
  with `vendor/xdiff/` (Git v2.54.0 xdiff).
- `src/`: the Python reference (v0) and the ctypes hybrid (v1).
- `tests/`: `test_correctness.py` (Python reference) and
  `test_native_blame.py` (C engine), both against `git blame` as the oracle.
- `bench/`: `uninstrumented.py`, `fair_output.py`, `prepare.py`,
  `prepare_extended.py`, `plot_progression.py`, and the original instrumented
  harness (`run.py`, `analyze.py`, `profile.py`, `plot.py`, `presentation.py`,
  `worker.py`).
- `results/performance/` (v0), `results/optimized/` (v1), `results/v2/`,
  `results/v3/` (with charts).

## Build and run

```sh
make -C native all test
python3 -m unittest tests.test_correctness tests.test_native_blame -v

./native/pb_blame <repo> <revision> <path> \
  --mode <sequential|full|windowed> [--workers N] [--window W] \
  [--backend native|subproc] [--format json|porcelain|line-porcelain]
```

- `--mode`: `sequential` (one worker, stops when every line is resolved),
  `full` (every differing edge in parallel) or `windowed` (disjoint backward
  windows that double in size, starting at `--window W`, default 8).
- `--workers N`: 1–32.
- `--backend`: `native` (in-process `.git` reader, the default; falls back
  to `subproc` for complex revisions, worktrees, alternates or non-v2 packs)
  or `subproc`.
- Exit codes: 0 success, 1 error, 2 input outside the supported scope.

## Reproduce the v2/v3 benchmarks

```sh
make -C native all test
python3 -m venv .venv && .venv/bin/pip install -r bench/requirements.txt
git clone https://github.com/madler/zlib.git .bench-workloads/zlib
python3 -m bench.prepare --zlib .bench-workloads/zlib
python3 -m bench.prepare_extended --zlib .bench-workloads/zlib
python3 -m bench.uninstrumented --workloads results/v3/workloads_extended.json \
  --binary native/pb_blame --backend native --all-workers --repeats 15 \
  --output results/v3/uninstrumented_extended.json \
  --breakdown-output results/v3/breakdown_extended.json
python3 -m bench.fair_output --workloads results/v3/workloads_extended.json \
  --binary native/pb_blame --repeats 15 --output results/v3/fair_output.json
.venv/bin/python -m bench.plot_progression
```

v0/v1 harness: `python3 -m tests.report`, `python3 -m src REPO REV FILE`,
`python3 -m bench.worker REPO REV FILE --mode windowed --workers 8`, and
`.venv/bin/python -m bench.run --repeats 10` followed by `bench.analyze`,
`bench.profile` and `bench.plot`.
