# Limitations (2026-12-01)

What the current evidence for the `--threads` patch does and does not show.
Limitations of the earlier standalone engine are in
[archive/limitations-standalone.md](archive/limitations-standalone.md).

## Evidence

- **One machine.** Apple M4 with 4 performance and 6 efficiency cores. Thread
  counts above 4 land on the slower efficiency cores, so this machine cannot
  separate "the serial main thread saturates" from "there are only four fast
  cores". A machine with many fast cores is needed for any claim about
  thread scaling.
- **Warm caches only.** No cold-cache runs, no CPU pinning, no frequency
  control.
- **Variation between sessions.** About ±15% on this laptop. Comparisons are
  only valid within one interleaved session.
- **Depths tuned on git.git.** The constants 256 and 16 were chosen on
  git.git, which is why it is not one of the evaluation repositories.
- **Three evaluation repositories.** Results cover Linux, llvm-project, and
  SQLite (five hot and twelve size-stratified random files each, at one pinned
  revision); see [evaluation.md](evaluation.md).

## Design scope

- **Only the diffs run in parallel.** The commit walk, tree diffs
  (`find_origin`), blob reads and bookkeeping stay on the main thread, which
  bounds the speedup. Parallelizing `find_origin` would raise the ceiling but
  needs Git's diff machinery (the global `diff_queued_diff`) made thread-safe.
- **Fixed depth.** The depth is a constant chosen by whether Bloom filters
  exist. It does not adapt to the history or the file. The budget counts
  commits, not queued diffs, so files that change rarely get little
  parallelism from a given depth.
- **Options that take the stock path:** `-M`/`-C`, `--reverse`,
  `--ignore-rev`, and builds without pthreads. Partial clones and paths with
  external text conversion also use the stock walk.
- **Diagnostics:** trace2's Bloom-filter query counters include the
  lookahead's queries. Blame output itself is unchanged.

## Correctness

The evidence is empirical: byte-for-byte sweeps, Git's own blame tests
forced multithreaded, and sanitizer builds. It is not a proof for every
history, option combination or platform. Only macOS/arm64 has been tested.

## Novelty

Threading `git blame` was proposed in 2019 (Tavares); see
[novelty-review.md](novelty-review.md). The paper's claims rest on the
lookahead design and the depth analysis. A full audit of Git mailing-list
patches has not been done.
