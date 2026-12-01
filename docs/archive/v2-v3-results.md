# Standalone C + In-Process `.git` Reader Results (v2 & v3, 2026-11-29)

> **Archived (standalone-engine phase).** Not the paper's subject; see [../paper-focus.md](../paper-focus.md) and [README.md](README.md).

Moving from the GIL-bound Python + ctypes prototype (`v1`) to a standalone portable POSIX C11 binary (`native/pb_blame`) with compact interval summaries, parallel tree/blob decompression, and in-process `.git` packfile/loose-object access (`v3`) makes parallel `git blame` **2.08–11.43× faster than native `git blame --line-porcelain`** end-to-end across all 9 workloads, and **1.48–2.45× faster** even under equal-byte `--porcelain` output.

All measurements below were recorded on Apple Silicon M4 (10 logical CPUs: 4 Performance + 6 Efficiency cores, macOS 26 / Darwin 25.6.0, `git version 2.54.0 (Apple Git-157)`) using 15 interleaved repetitions per configuration with `stdout` discarded (`bench/uninstrumented.py`, `bench/fair_output.py`), after verifying 100% exact oracle attribution parity against `git blame --line-porcelain`.

---

## Architecture Progression (`v0` → `v1` → `v2` → `v3`)

| Workload | Native `git` (`--line-porcelain`) | `v0` Python + `git diff` (hist.) | `v1` Python + ctypes xdiff | `v2` C11 + `subproc` I/O | `v3` C11 + in-process `.git` | Best `v3` Speedup |
|---|---:|---:|---:|---:|---:|---:|
| `zlib_deflate` (128 rev) | 16.6 ms | 0.013× (2340 ms) | 0.24× (71.3 ms) | 1.11× (15.4 ms) | **3.02× (5.5 ms, full-8)** | **3.02×** |
| `zlib_inflate` (128 rev) | 13.6 ms | 0.011× (2256 ms) | 0.22× (62.6 ms) | 1.01× (14.4 ms) | **3.00× (4.5 ms, full-4)** | **3.00×** |
| `persistent` (48 rev, 12k) | 46.8 ms | 0.059× (1321 ms) | 0.49× (96.4 ms) | 2.83× (17.0 ms) | **7.42× (6.3 ms, full-8)** | **7.42×** |
| `recent_rewrite` (48 rev, 12k) | 48.1 ms | 0.065× (1285 ms) | 0.73× (66.6 ms) | 4.48× (10.8 ms) | **10.74× (4.5 ms, win-4)** | **10.74×** |

Notes:
- `v0` ratios are historical from `results/performance/summary.csv` (measured on a different machine).
- `v1` (`results/v3/v1_same_machine.json`), `v2` (`results/v2/uninstrumented.json`), and `v3` (`results/v3/uninstrumented.json`) are all measured uninstrumented on this same M4 machine.

![Progression v0 to v3](../../results/v3/charts/progression.png)

---

## Stage 1 (`v2`) vs Stage 2 (`v3`) Internal Breakdown

Stage 1 (`v2`, `--backend subproc`) replaced Python startup, dense per-line tuples, and serial composition with compact `O(#hunks)` interval segments, lazy `cat-file --batch` blob loading, and parallel binary-tree reduction in C11 + `pthreads`. On the 12,000-line workloads, `v2` immediately beat native by **2.83–4.48×**, while on the small 128-commit `zlib` files it only reached **1.01–1.11×** parity because spawning the 5 Git subprocesses (`history_seconds`: 8.85–9.35 ms) and serial `cat-file --batch` reads (`object_seconds`: 1.47–2.53 ms) still dominated 90% of internal runtime.

Stage 2 (`v3`, `--backend native`) replaces Git subprocess plumbing with an `mmap`-based packfile v2 + loose-object reader and lock-free parallel `zlib` decompression across worker threads (with a shared mutex-guarded `OFS_DELTA`/`REF_DELTA` base cache and automatic fallback to `subproc` for exotic worktrees/rev-specs). Stage 3 further parallelizes per-commit tree validation across workers.

Internal median stage breakdown (`results/v2/breakdown.json` vs `results/v3/breakdown.json`, ms):

| Workload (config) | History & scope | Blob I/O + zlib | Edge xdiff + segs | Interval compose | Origin + output | Internal total |
|---|---:|---:|---:|---:|---:|---:|
| `zlib_deflate` v2 (`full-8`) | 8.85 | 2.53 | 0.68 | 0.15 | 0.07 | 12.68 |
| `zlib_deflate` v3 (`full-1`) | 1.48 | 1.84 | 2.65 | 0.04 | 0.06 | 6.13 |
| `zlib_deflate` v3 (`full-8`) | **1.23** | **0.71** | **0.68** | 0.13 | 0.06 | **2.96** |
| `zlib_inflate` v2 (`full-8`) | 9.35 | 1.47 | 0.45 | 0.11 | 0.06 | 11.94 |
| `zlib_inflate` v3 (`full-4`) | **1.05** | **0.36** | **0.50** | 0.06 | 0.04 | **2.09** |
| `persistent` v2 (`full-8`) | 5.81 | 7.18 | 1.20 | 0.11 | 0.29 | 14.97 |
| `persistent` v3 (`full-1`) | 0.20 | 5.26 | 4.20 | 0.01 | 0.28 | 9.95 |
| `persistent` v3 (`full-8`) | **0.25** | **1.94** | **1.05** | 0.10 | 0.27 | **3.74** |
| `recent_rewrite` v2 (`win-8`) | 4.88 | 2.16 | 0.71 | 0.05 | 0.28 | 8.34 |
| `recent_rewrite` v3 (`win-4`) | **0.21** | **0.86** | **0.69** | 0.02 | 0.25 | **2.10** |

![Stage breakdown](../../results/v3/charts/stage_breakdown.png)

---

## Deeper Realistic Workloads & Strong Scaling (`1 → 2 → 4 → 8` Workers)

To map the history-depth crossover and strong scaling beyond 128 commits, `bench/prepare_extended.py` adds 5 deeper workloads alongside the original 4 (`results/v3/workloads_extended.json`), including `zlib`'s full 1,244-commit merge-free linear prefix and two 256-commit / 16,000-line generated repos (`results/v3/uninstrumented_extended.json`):

| Workload | Commits | Head lines | Native `git` | `v3` `full-1` | `v3` `full-2` | `v3` `full-4` | `v3` `full-8` | Best `v3` (incl. `win`/`seq`) | Self-scaling `T(1)/T(best)` | Speedup vs native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `zlib_deflate` | 128 | 1,941 | 16.7 ms | 8.7 ms | 6.6 ms | 5.6 ms | **5.6 ms** | 5.6 ms (`full-8`) | 1.57× | **3.00×** |
| `zlib_inflate` | 128 | 1,501 | 13.6 ms | 6.3 ms | 5.1 ms | **4.6 ms** | 4.6 ms | 4.6 ms (`full-4`) | 1.37× | **2.98×** |
| `zlib_deflate_512` | 512 | 2,217 | 23.9 ms | 15.7 ms | 11.1 ms | **9.1 ms** | 9.3 ms | 9.1 ms (`full-4`) | 1.72× | **2.62×** |
| `zlib_deflate_1244` | 1,244 | 2,221 | 30.9 ms | 23.7 ms | 16.8 ms | **13.9 ms** | 15.0 ms | 13.9 ms (`full-4`) | 1.71× | **2.23×** |
| `zlib_inflate_1244` | 1,244 | 1,440 | 24.0 ms | 17.1 ms | 13.0 ms | **11.5 ms** | 13.0 ms | 11.5 ms (`full-4`) | 1.49× | **2.08×** |
| `persistent` | 48 | 12,000 | 46.7 ms | 12.6 ms | 8.5 ms | 6.5 ms | **6.4 ms** | 6.4 ms (`full-8`) | 1.98× | **7.35×** |
| `recent_rewrite` | 48 | 12,000 | 48.0 ms | 12.9 ms | 8.7 ms | 6.6 ms | 6.3 ms | **4.6 ms** (`win-4`) | 2.04× (`full`) | **10.40×** |
| `deep_persistent` | 256 | 16,000 | 116.1 ms | 93.1 ms | 52.9 ms | 33.9 ms | **29.8 ms** | 29.8 ms (`full-8`) | **3.12×** | **3.89×** |
| `deep_rewrite` | 256 | 16,000 | 61.7 ms | 94.0 ms | 53.5 ms | 34.1 ms | 29.5 ms | **5.4 ms** (`win-4`) | **3.18×** (`full`) | **11.43×** |

Key observations:
1. **Crossover & deep history (`zlib` 128 → 512 → 1,244):** Even at 1,244 commits (only 163 modified `deflate.c` edges and 1,080 identity edges), `v3` outperforms native `git blame --line-porcelain` by **2.08–2.23×**. Note that on `zlib_deflate_1244`, `v3` still walks and validates all 1,244 root trees up front (~6.1 ms at 4 workers), whereas `full-8` spills onto Apple M4's 6 slower Efficiency cores (7.8 ms history vs 6.1 ms on 4 P-cores).
2. **Strong scaling grows with work per query:** On `deep_persistent` (256 commits × 16,000 lines = ~81 MB diff input), end-to-end scaling reaches **3.12×** (`93.1 ms → 29.8 ms`), and internal compute scales **3.56×** (`88.5 ms → 24.8 ms`) across the 4P+6E cores.
3. **Speculative windowing (`deep_rewrite`):** On `deep_rewrite` (full rewrite at commit 250), `full-8` takes `29.5 ms` while `windowed-4` stops after the first 8-commit window and finishes in **`5.4 ms` (`11.43×` faster than native)**, loading only ~2.5% of the blob payload.

![Strong scaling and 9-workload summary](../../results/v3/charts/strong_scaling.png)

---

## Fair Output-Cost Comparison (`--line-porcelain` vs `--porcelain` vs `json`)

Native `git blame --line-porcelain` repeats full commit metadata (`author`, `committer`, `summary`, `previous`/`boundary`, `filename`) on every single output line (3.9–6.0 MB on the 12k–16k-line workloads), whereas `pb_blame`'s default `--format json` emits compact `[commit, orig_line, final_line]` triples (0.66–0.89 MB). To measure compute + I/O fairly at equal output volume, `pb_blame` implements `--format line-porcelain` and `--format porcelain` (`bench/fair_output.py`, `results/v3/fair_output.json`):

| Workload | `git --line-porcelain` | `pb_blame --format line-porcelain` (8w) | Equal `line-porcelain` speedup | `git --porcelain` | `pb_blame --format porcelain` (8w) | Equal `porcelain` speedup | `pb_blame --format json` (8w) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `zlib_deflate` (128) | 16.7 ms (737 KB) | 5.7 ms (736 KB) | **2.90×** | 10.8 ms (183 KB) | 5.8 ms (182 KB) | **1.87×** | 5.6 ms (104 KB) |
| `zlib_inflate` (128) | 13.6 ms (588 KB) | 4.9 ms (588 KB) | **2.80×** | 9.2 ms (139 KB) | 4.9 ms (139 KB) | **1.86×** | 4.8 ms (81 KB) |
| `zlib_deflate_512` | 24.2 ms (872 KB) | 10.0 ms (870 KB) | **2.43×** | 17.1 ms (221 KB) | 9.9 ms (220 KB) | **1.73×** | 9.7 ms (120 KB) |
| `zlib_deflate_1244` | 31.1 ms (892 KB) | 15.6 ms (890 KB) | **1.99×** | 24.1 ms (231 KB) | 15.6 ms (229 KB) | **1.54×** | 15.3 ms (120 KB) |
| `zlib_inflate_1244` | 24.1 ms (575 KB) | 13.4 ms (574 KB) | **1.79×** | 20.0 ms (151 KB) | 13.3 ms (150 KB) | **1.50×** | 13.0 ms (78 KB) |
| `persistent` (12k) | 47.0 ms (3.92 MB) | 7.1 ms (3.92 MB) | **6.63×** | 15.2 ms (876 KB) | 6.9 ms (876 KB) | **2.22×** | 6.6 ms (662 KB) |
| `recent_rewrite` (`win-8`) | 48.3 ms (4.48 MB) | 5.5 ms (4.48 MB) | **8.81×** | 12.5 ms (961 KB) | 5.2 ms (961 KB) | **2.39×** | 5.1 ms (662 KB) |
| `deep_persistent` (16k) | 116.6 ms (5.56 MB) | 32.1 ms (5.56 MB) | **3.64×** | 72.0 ms (1.24 MB) | 30.9 ms (1.24 MB) | **2.33×** | 30.8 ms (890 KB) |
| `deep_rewrite` (`win-8`) | 62.2 ms (6.01 MB) | 6.3 ms (6.01 MB) | **9.85×** | 14.6 ms (1.30 MB) | 6.1 ms (1.30 MB) | **2.38×** | 5.9 ms (890 KB) |

Two takeaways stand out:
1. A substantial fraction of native Git's `47–48 ms` on `persistent` / `recent_rewrite` (`--line-porcelain`) really was output serialization (`git --porcelain` drops to `12.5–15.2 ms`).
2. Even with identical output bytes (`--format porcelain` vs `git --porcelain`, and `--format line-porcelain` vs `git --line-porcelain`), **`pb_blame` beats native Git on all 9 workloads by 1.50–2.39× (`--porcelain`) and 1.79–9.85× (`--line-porcelain`)**.

![Fair output comparison](../../results/v3/charts/fair_output.png)

---

## Correctness Verification

- **C interval algebra (`native/test_intervals`):** 1,000 randomized compatible triples (associativity, identities, terminal absorption) + hunk conversion and line-count edge cases — passed.
- **Python reference suite (`tests.test_correctness`):** 9/9 test methods passed.
- **C binary test suite (`tests.test_native_blame`):** 8/8 test methods passed (0 mismatches across 111 histories / 731 sequential comparisons, parallel `full`/`windowed` 1/2/4 workers, packed `OFS_DELTA` + annotated tags + `packed-refs` + nested subdirs, `HEAD~1` fallback to `subproc`, `--format porcelain`/`line-porcelain`, and all conservative scope rejections exiting with code `2`).
- **Benchmark oracle verification:** 99/99 workload-configuration-format pairs across all 9 workloads (`sequential`, `full-{1,2,4,8}`, `windowed-{1,2,4,8}`, `--format porcelain`, `--format line-porcelain`) verified with 0 mismatches against `git blame --line-porcelain` (`bench/fair_output.py` also re-checks every output against the native oracle before timing).
