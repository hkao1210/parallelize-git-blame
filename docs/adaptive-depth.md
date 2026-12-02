# Adaptive lookahead depth (parked, 2026-12-01)

Not in the paper. The paper keeps the fixed rule (depth 256 with Bloom
filters, 16 without) and lists an adaptive depth as future work. This note
records the work-in-progress so it can be picked up again.

## Why

No fixed depth works across repositories without Bloom filters. On git.git,
depth 16 is best (hot files 1.08× at 16 vs 1.02× at 256; random files 0.93×
at 256). On Linux, llvm-project and SQLite, depth 256 beats 16 in all six
conditions without Bloom filters (results/eval/figures/conditions.csv). What
decides it (dead branches per useful diff, commits per diff) is only known
during the walk.

## The policy (results/git-threads/git-blame-adaptive-wip.patch)

A full patch against Git v2.54.0 (the fixed-depth patch plus the policy).
Every 32 needed diffs or 1,024 lookahead expansions, `prefetch_adapt()`
compares:

- waste: main-thread time spent expanding origins that later turned out dead
  (each expansion is timed), and
- gain: diff time of jobs the main loop found finished or running (each
  worker diff is timed).

If waste > gain, the depth halves; otherwise, if more than 10% of needed
diffs were not ready, it doubles. Bounds 16 to 1024; start 256 with Bloom
filters, 64 without. `GIT_TEST_BLAME_LOOKAHEAD` still fixes the depth and
disables adaptation, so fixed-depth results stay comparable. The trace line
(`GIT_TRACE_BLAME_PREFETCH=1`) adds `adaptive depth_lo depth_hi grows shrinks
dead_expanded gain_ms waste_ms`.

## Status

- Both patches had the frontier ordered oldest first (see
  docs/evaluation.md); the saved WIP patch is fixed too, which invalidates the
  v1 tuning numbers below as well.

- Tuning pass v1 (results/tune/v1.txt), on git.git only, with an earlier
  version that estimated waste as dead expansions × average expansion cost:
  without Bloom filters it matched the best fixed depth (hot 1.078× vs 1.080×
  with no commit-graph, 1.139× vs 1.125× with a plain one) and settled near 16
  on its own. With Bloom filters it shrank too often (1.509× vs 1.518× at
  fixed 256, 1.563× at 1024): the average overstated the cost of cheap dead
  expansions. The depth also flapped (10 to 16 grows and shrinks per hot file).
- The saved patch times each expansion instead. It builds and passed a smoke
  test; it has not been tuned (pass v2 was stopped: the laptop went to battery
  and Low Power Mode, which invalidated timings), and the correctness checks
  (Git's blame tests, bench/git_blame_equivalence.sh, ASan/TSan) have not been
  rerun on it.

## To resume

```sh
# Source and build (SDK 27 cannot be linked by the current ld; use 26.5)
export SDKROOT=/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk
cp -R .bench-workloads-eval/build/git-src .bench-workloads-eval/build/git-adaptive   # clean v2.54.0
git -C .bench-workloads-eval/build/git-adaptive apply ../../../results/git-threads/git-blame-adaptive-wip.patch
make -C .bench-workloads-eval/build/git-adaptive -j10 NO_GETTEXT=1 NO_OPENSSL=1 NO_CURL=1 NO_EXPAT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 CFLAGS="-O2 -g" git
# Tune on git.git only, on AC power
caffeinate -i python3 -m bench.tune_adaptive --label v2 > results/tune/v2.txt
# Then the evaluation's adaptive phases (about 4 h)
caffeinate -i python3 -m bench.run_eval --phases adaptive,threads_adaptive \
    --stock .bench-workloads-eval/build/git-src/git --patched .bench-workloads-eval/build/git-adaptive/git
.venv/bin/python -m bench.eval_figures   # adds adaptive.csv, adaptive_files.csv and an "adaptive" point
```

Next tuning steps: check that the Bloom-filter under-growth is gone, then add a
dead zone (grow only when waste is well below gain) if the depth still flaps.
