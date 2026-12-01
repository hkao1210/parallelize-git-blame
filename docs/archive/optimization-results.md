# Process-overhead fixes: results (2026-11-29)

> **Archived (standalone-engine phase).** Not the paper's subject; see [../paper-focus.md](../paper-focus.md) and [README.md](README.md).

> **Update:** All three next steps below—plus in-process `.git` packfile/loose-object I/O, parallel tree validation, and parallel `zlib` decompression—have now been implemented in `native/pb_blame` (`v2` & `v3`), achieving **2.08–11.43×** uninstrumented speedup over native `git blame --line-porcelain`. See [v2-v3-results.md](v2-v3-results.md).

The profile in `profiling-observations.md` showed 273 Git subprocess launches per
zlib `deflate.c` query, with most time spent waiting on them. This change removes
almost all of them. Measured on a different machine (Apple Silicon, macOS 26) from
the original numbers, so compare ratios to native, not absolute times across reports.

## Changes

| Change | Process launches before → after (deflate) |
|---|---|
| Diffs computed in-process with the vendored Git v2.54.0 xdiff via ctypes (`native/pb_xdiff.c`, `src/xdiff.py`) | 68 `git diff` → 0 |
| Tree state tracked from one `git log --raw -z --no-renames` instead of `ls-tree -r` per commit | 128 → 1 |
| Blobs read through one `git cat-file --batch` | ~70 → 1 |
| Setup queries merged into one `rev-parse` and started concurrently with `log`/`cat-file` | 7 sequential → 5 overlapping |
| On macOS, exec the developer-directory git instead of the `/usr/bin/git` xcrun shim (~23 ms vs ~7 ms per launch here) | — |
| Identity edges (unchanged blob) skip the dense compose | — |

The xdiff wrapper reproduces `git diff --diff-algorithm=myers --indent-heuristic -U0`:
same flags, plus a port of Git's `trim_common_tail`, which `xdi_diff` applies when
context is zero. Equivalence evidence: identical hunks for all 2,154 modified text-file
edges in zlib's first 600 first-parent commits, a new randomized regression test
(`test_xdiff_matches_git_diff`) covering indent-heuristic sliding, CR, missing final
LF, and multi-KiB common tails, and 400/400 benchmark outputs matching native blame.
`PARALLEL_BLAME_DIFF=git` restores the old per-edge `git diff` backend for A/B runs.

## End-to-end results

Uninstrumented wall time (`bench/uninstrumented.py`, 15 interleaved runs, stdout
discarded; `results/optimized/uninstrumented.json`):

| Workload | Native (ms) | Sequential (ms) | Full-8 (ms) | Windowed-8 (ms) | Native/best custom | Before (from day3_decision.md) |
|---|---:|---:|---:|---:|---:|---:|
| zlib_deflate | 35.7 | 133.8 | 141.3 | 140.1 | 0.27× | 0.013× |
| zlib_inflate | 28.4 | 121.9 | 128.5 | 136.0 | 0.23× | 0.011× |
| persistent | 99.5 | 187.2 | 187.4 | 184.3 | 0.54× | 0.059× |
| recent_rewrite | 95.2 | 125.4 | 185.1 | 129.1 | 0.76× | 0.065× |

Custom is now 1.3–4.4× slower than native (was 15–92×), roughly 17× faster
than before on zlib. **Still a PIVOT for the "faster than native" claim**: no
workload beats native.

The instrumented harness (`bench.run`, `results/optimized/summary.csv`) shows
native 1.4–1.8× slower than it runs uninstrumented. Its 5 ms psutil sampler
competes for the GIL with the thread draining stdout, and native writes ~3 MB of
line-porcelain versus the worker's compact JSON. Its native/custom ratios are
therefore biased toward custom (it reports recent_rewrite sequential at 1.29×
"faster"). Use it for stage breakdowns and correctness, not for ratios.

## Where the remaining time goes (deflate, instrumented medians)

~20 ms Python interpreter startup and ~30 ms imports (fixed per invocation), ~22 ms
history (dominated by the overlapped Git launches and raw-log parsing), ~5 ms blob
reads, ~31 ms edge stage, ~8 ms compose. On the 12,000-line generated files,
dense compose is ~37–47 ms in full mode.

**Parallelism no longer helps.** Full-1 and full-8 edge stages are within noise
(deflate 33.5 vs 31.5 ms). Each diff is now sub-millisecond C. The edge stage is
dominated by GIL-bound Python building the dense mapping tuples, so threads
cannot overlap it. The old 2.7–3.75× edge-stage speedups came from overlapping
process startup, which no longer exists.

## Next steps, by expected payoff

1. Emit run-length mappings (unchanged ranges) instead of per-line tuples, and
   compose intervals. This removes the per-line Python work in both the edge
   stage and compose.
2. Move mapping construction and compose into the C library, so threads release
   the GIL for the whole edge task and parallelism has something to overlap.
3. Lazily load blobs/diffs in sequential and windowed modes (all history is still
   validated and every unique blob still read up front).
