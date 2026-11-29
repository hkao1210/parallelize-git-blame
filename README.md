<img src="assets/icon.svg" width="64" height="64" alt="">

# Speculative Parallel Git Blame

Correctness-first parallel `git blame` engine for linear histories, progressing from a Python reference (`v0`) and ctypes xdiff hybrid (`v1`) to a standalone portable POSIX C11 + `pthreads` binary (`v2`/`v3`) that beats native `git blame` end-to-end while maintaining **0 attribution mismatches** against `git blame --line-porcelain`.

See [v2/v3 results](docs/v2-v3-results.md), [semantics](docs/semantics.md), [benchmark method](docs/benchmark-method.md), and [prior-art review](docs/novelty-review.md).

---

## Measured Results (`v0 → v1 → v2 → v3`)

Measured on Apple Silicon M4 (10 CPUs: 4 Performance + 6 Efficiency cores, macOS 26, `git 2.54.0`) across **15 interleaved uninstrumented runs** with `stdout` discarded (`bench/uninstrumented.py`, `bench/fair_output.py`), with 100% oracle parity verified against `git blame --line-porcelain`:

| Workload | Native `git` (`--line-porcelain`) | `v0` Python + `git diff` (hist.) | `v1` Python + ctypes xdiff | `v2` C11 + `subproc` I/O | `v3` C11 + in-process `.git` | `v3` Equal `--porcelain` vs `git --porcelain` |
|---|---:|---:|---:|---:|---:|---:|
| `zlib_deflate` (128 rev) | 16.6 ms | 0.013× | 0.24× (71.3 ms) | 1.11× (15.4 ms) | **3.02× (5.5 ms, `full-8`)** | **1.87×** (5.8 vs 10.8 ms) |
| `zlib_inflate` (128 rev) | 13.6 ms | 0.011× | 0.22× (62.6 ms) | 1.01× (14.4 ms) | **3.00× (4.5 ms, `full-4`)** | **1.86×** (4.9 vs 9.2 ms) |
| `zlib_deflate_512` (512 rev) | 23.9 ms | — | — | — | **2.62× (9.1 ms, `full-4`)** | **1.73×** (9.9 vs 17.1 ms) |
| `zlib_deflate_1244` (1,244 rev) | 30.9 ms | — | — | — | **2.23× (13.9 ms, `full-4`)** | **1.54×** (15.6 vs 24.1 ms) |
| `zlib_inflate_1244` (1,244 rev) | 24.0 ms | — | — | — | **2.08× (11.5 ms, `full-4`)** | **1.50×** (13.3 vs 20.0 ms) |
| `persistent` (48 rev, 12k lines) | 46.8 ms | 0.059× | 0.49× (96.4 ms) | 2.83× (17.0 ms) | **7.42× (6.3 ms, `full-8`)** | **2.22×** (6.9 vs 15.2 ms) |
| `recent_rewrite` (48 rev, 12k lines) | 48.1 ms | 0.065× | 0.73× (66.6 ms) | 4.48× (10.8 ms) | **10.74× (4.5 ms, `win-4`)** | **2.39×** (5.2 vs 12.5 ms) |
| `deep_persistent` (256 rev, 16k lines) | 116.1 ms | — | — | — | **3.89× (29.8 ms, `full-8`)** | **2.33×** (30.9 vs 72.0 ms) |
| `deep_rewrite` (256 rev, 16k lines) | 61.7 ms | — | — | — | **11.43× (5.4 ms, `win-4`)** | **2.38×** (6.1 vs 14.6 ms) |

Charts in `results/v3/charts/`: [`progression.png`](results/v3/charts/progression.png), [`stage_breakdown.png`](results/v3/charts/stage_breakdown.png), [`strong_scaling.png`](results/v3/charts/strong_scaling.png), and [`fair_output.png`](results/v3/charts/fair_output.png).

---

## Build & Run (`native/pb_blame`)

### Prerequisites
- **macOS:** Xcode Command Line Tools (`cc`, `make`, `git`, `zlib`) + Python 3.10+.
- **Ubuntu / Debian / WSL:** `sudo apt-get install build-essential zlib1g-dev git python3` (note: `native/pb_blame` is pure POSIX C11 + `-lpthread -lz`, ready to run on multi-socket or high-core-count Linux/WSL hosts).

### Compile & Run All Correctness Tests
```sh
make -C native all test
python3 -m unittest tests.test_correctness tests.test_native_blame -v
```

### CLI Usage
```sh
./native/pb_blame <repo> <revision> <path> \
  --mode <sequential|full|windowed> \
  [--workers N] \
  [--window W] \
  [--backend native|subproc] \
  [--format json|porcelain|line-porcelain]
```
- `--mode`: `sequential` (1 worker, stops early when all lines resolve), `full` (processes every differing edge in parallel), or `windowed` (disjoint geometrically doubling backward windows starting at `--window W`, default `8`).
- `--workers N`: `1..32` (`sequential` requires `1`).
- `--backend`: `native` (default, in-process `.git` packfile v2 + loose-object reader with parallel tree validation and parallel `zlib` blob decompression; automatically falls back to `subproc` for complex rev-specs like `HEAD~1`, worktree `.git` files, alternates, or non-v2 packs) or `subproc` (`git rev-parse`/`log`/`cat-file --batch`).
- `--format`: `json` (default compact `[origin_commit, original_line, final_line]` triples + stage `stats`), `porcelain`, or `line-porcelain`.
- **Exit codes:** `0` = success, `1` = runtime/usage error, `2` = conservative scope rejection (`Unsupported: ...`).

---

## Architecture & Repository Map

- **`native/` (Standalone C11 engine + vendored Git v2.54.0 `xdiff`):**
  - `pb_blame.c`: CLI driver, window scheduler, parallel xdiff + parallel binary-tree interval reduction, JSON & porcelain serializers.
  - `pb_intervals.h` / `pb_intervals.c`: compact `O(#hunks)` run-length interval summaries (`pb_summary_t`) and associative composition (`pb_compose`).
  - `pb_pool.h`: portable persistent `pthread` worker pool (no `pthread_barrier_t`, compatible with macOS & Linux).
  - `pb_git.h` / `pb_git_native.c`: zero-subprocess `.git` reader (`mmap` packfile v2 + loose objects, shared thread-safe delta cache for `OFS_DELTA`/`REF_DELTA`, parallel tree `.gitattributes`/existence validation, parallel `zlib` blob decompression).
  - `pb_git_subproc.c`: persistent `cat-file --batch` + overlapped Git subprocess backend and automatic fallback dispatcher.
  - `pb_xdiff.c` / `pb_xdiff.h` + `vendor/xdiff/`: Git v2.54.0 Myers diff with `XDF_INDENT_HEURISTIC`, `-U0`, and `trim_common_tail`.
  - `test_intervals.c` & `Makefile`: C unit tests for interval algebra (1,000 random triples) and build rules.
- **`src/` (Original Python reference & `v1` ctypes hybrid, kept intact):**
  - `history.py`, `diff_map.py`, `provenance.py`, `schedulers.py`, `xdiff.py`, `oracle.py`, `__main__.py`.
- **`tests/`:**
  - `test_correctness.py`: 111 histories / 731 revision comparisons + xdiff parity + scope rejections for the Python reference.
  - `test_native_blame.py`: equivalent full correctness suite + packed `OFS_DELTA`, annotated tags, `HEAD~1` fallback, and `--format porcelain`/`line-porcelain` verification for `native/pb_blame`.
- **`bench/`:**
  - `uninstrumented.py`: clean 15-repeat interleaved wall-clock runner (stdout discarded, optional `--breakdown-output`).
  - `prepare.py` / `prepare_extended.py`: deterministic workload generators (4 original + 5 deeper real/generated workloads).
  - `fair_output.py`: equal-output-byte comparison (`--line-porcelain`, `--porcelain`, `json`) with pre-timing oracle verification.
  - `plot_progression.py`: regenerates the `results/v3/charts/` figures.
  - `run.py`, `analyze.py`, `profile.py`, `plot.py`, `presentation.py`: original instrumented `v0`/`v1` harness.
- **`docs/` & `results/`:**
  - `docs/v2-v3-results.md`: full `v2`/`v3` analysis, stage breakdowns, scaling, and fair-output findings.
  - `docs/optimization-results.md`, `docs/day3_decision.md`, `docs/profiling-observations.md`: earlier `v0`/`v1` pivot reports.
  - `results/performance/` (`v0`), `results/optimized/` (`v1`), `results/v2/` (`v2`), `results/v3/` (`v3` + extended 9-workload + fair-output JSONs + charts).

---

## Scope & Caveats

Attribution triples are `[origin_commit, original_line, final_line]`, one-based. All runs ignore global/system Git config and global attributes (`GIT_CONFIG_NOSYSTEM=1`, `GIT_CONFIG_GLOBAL=/dev/null`, `core.attributesFile=/dev/null`).

- **Supported scope:** complete single-parent linear history without merges, ignored revisions, rename ancestry (target regular file must exist in every nonempty tree; empty commits before creation are allowed), binary NUL content, `.gitattributes` (working-tree, repo, or historical), shallow clones, grafts, replace refs, or custom `diff.*`/`blame.*`/`include.*` local config. Unsupported inputs fail explicitly (exit code `2`). See [semantics](docs/semantics.md).
- **Benchmark caveats:** warmed OS-cache runs on one machine (`zlib` + generated controls); `v3` still validates all historical trees up front to uphold the strict scope guarantee, which bounds speedup on very deep sparse histories (e.g., 1,244 commits).

---

## Reproduce `v2` / `v3` Benchmarks on a Fresh Machine

```sh
make -C native all test
python3 -m venv .venv
.venv/bin/pip install -r bench/requirements.txt

# Generate original 4 workloads (clones zlib into .bench-workloads/zlib)
git clone https://github.com/madler/zlib.git .bench-workloads/zlib
python3 -m bench.prepare --zlib .bench-workloads/zlib

# Generate extended 9-workload manifest (adds zlib 512/1244 + 256-rev 16k-line repos)
python3 -m bench.prepare_extended --zlib .bench-workloads/zlib

# Run uninstrumented 15-repeat benchmarks & fair output-cost comparison
python3 -m bench.uninstrumented \
  --workloads results/v3/workloads_extended.json \
  --binary native/pb_blame --backend native --all-workers --repeats 15 \
  --output results/v3/uninstrumented_extended.json \
  --breakdown-output results/v3/breakdown_extended.json

python3 -m bench.fair_output \
  --workloads results/v3/workloads_extended.json \
  --binary native/pb_blame --repeats 15 \
  --output results/v3/fair_output.json

.venv/bin/python -m bench.plot_progression
```

<details>
<summary>Historical v0 / v1 Python benchmark commands (preserved)</summary>

```sh
python3 -m unittest tests.test_correctness -v
python3 -m tests.report
python3 -m src /path/to/repo HEAD file.txt
python3 -m bench.worker /path/to/repo HEAD file.txt --mode windowed --workers 8
.venv/bin/python -m bench.run --repeats 10
.venv/bin/python -m bench.analyze
.venv/bin/python -m bench.profile
.venv/bin/python -m bench.plot
```

</details>
