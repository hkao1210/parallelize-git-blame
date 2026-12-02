# Paper focus (decided 2026-12-01)

## One-sentence thesis

Speculative lookahead can parallelize `git blame` inside stock Git without
changing a byte of its output, and **how far ahead to speculate is the
decisive design parameter**: the right depth depends on how cheap one
speculative step is, which depends on the repository's history shape and on
whether it has changed-path Bloom filters.

## Venue and name

PPoPP '27 (draft in `paper/`): ACM SIGPLAN two-column format, at most 10
pages including figures, double-blind, no appendix. The system is called
**Pblame**; the working title is "Pblame: Speeding up Git Blame With
Speculative Lookahead".

Numbers in the abstract must come from measurements. The draft abstract
still says "up to 2.1× ... on 32 threads", which is template text: no run
has used 32 threads. The measured best so far is 1.75–2.1× on git.git at
8 threads (2–4 threads get nearly all of it), before the evaluation
repositories.

## What the paper is about

**The subject is the in-Git patch (`git blame --threads`,
[git-blame-threads.md](git-blame-threads.md)), not the standalone engine.**
The patch answers the question a Git maintainer would ask ("should blame be
multithreaded?") with stock Git as the baseline, the same binary and every
option intact. The standalone C engine (v2/v3, [archive/](archive/README.md)) only
handles linear histories and is a different program, so its speedups are not
comparable to stock Git. It belongs in the paper as background and motivation
(how much parallelism exists if you rewrite everything), not as the result.

**The main axis is lookahead depth, not thread count.**

- Depth sets how much parallel work exists; threads only consume it. Two to
  four workers capture nearly all of the gain because the serial main thread
  (commit walk, tree diffs, blob reads, bookkeeping) becomes the bottleneck,
  and this machine has only four performance cores. That fits in one figure
  and one sentence. It is not a section.
- Depth produces the large effects and the interesting reversal:
  - With Bloom filters (git.git `diff.c`, 8 threads), depth 8 runs in 513 ms
    and depth 256 in 314 ms, against 660 ms for stock: 1.29× vs 2.10×.
  - Without a commit-graph, depth 256 makes `read-cache.c` *slower* than
    stock (1,212 vs 1,144 ms). Depth 16 is the only setting that beats stock
    on all three files.
  - Deep speculation pays when a lookahead step is cheap and costs time when
    each step is a full tree diff.

### The key mechanism: the budget is counted in commits, the work in diffs

The lookahead budget (`GIT_TEST_BLAME_LOOKAHEAD`, 256 or 16) limits how many
origins (roughly commits) the lookahead may run ahead of the main loop. At
each step it checks whether the file actually changed:

- **Changed** (about 7% of the commits blame visits on git.git): a diff is
  queued for a worker. This is the only parallel work.
- **Unchanged** (the rest): the blob is the same as the parent's, so blame
  passes every line through. There is nothing for a worker to do, but the
  step still uses up one unit of budget.

So a budget of 256 commits yields only about 18 queued diffs, and a budget of
16 yields about 1. The conversion rate from depth to diffs depends on how
often the file changes in the history being walked. That is why the best
depth differs between repositories and is what the evaluation must show.

## Claimed contributions

1. A speculative lookahead for `git blame` inside stock Git. It follows the
   main loop's own order and parent handling, tracks which branches are dead,
   and replays precomputed diffs in order, so output is byte-identical.
2. An analysis of the depth tradeoff: parallel work exposed vs. wasted
   speculation. It shows that the best depth depends on the cost of one
   lookahead step (commit-graph and Bloom filter state, tree size) and on how
   often the file changes.
3. An evaluation on three large repositories chosen for different conditions,
   separate from the repository used for tuning.
4. Correctness evidence: byte-for-byte sweeps, Git's own blame test suite
   forced multithreaded, and ASan/TSan builds.

Adaptive depth is future work (decided 2026-12-01, for page budget). The
paper keeps the fixed rule (256 with Bloom filters, 16 without) and reports
its cost as a finding: without Bloom filters the best depth beats the default
by up to 0.19 on hot files, while single merge-heavy files (Linux
`bpf_verifier.h`) need the shallow depth. The conclusion sketches the policy:
grow while the walk waits for diffs, shrink while expanded branches die, or
count the budget in queued diffs. Its counters already exist in the patch.

## Not claimed

- **Not that parallel blame is new.** Tavares (2019) proposed threading blame
  and thread-safe object access; see [novelty-review.md](novelty-review.md).
  Novelty rests on the lookahead design and the depth analysis, and should be
  phrased that way.
- **Not a general large speedup.** Gains are modest (1.3–1.8× on average for hot files with Bloom filters, up to 2.4× on one file, where they
  happen) and bounded by the serial main thread. Say so plainly.
- **Not about thread scaling.** No claim about many-core machines without
  measuring on one.

## Research questions

- **RQ1.** Is it safe? Byte-identical output, stock test suite, sanitizers.
- **RQ2.** How does lookahead depth affect speedup, and why? Show the
  mechanism: hit/waited/missed/dead counters and wasted lookahead steps
  against depth, not only wall time.
- **RQ3.** How does the best depth change with repository conditions:
  merge-heavy vs. linear, tree size, how often files change, and commit-graph
  state (none / plain / Bloom)?
- **RQ4.** Where is the ceiling? Amdahl's law for xdiff-only parallelism,
  thread saturation, and what remains serial.

## Evaluation design

**Development repository (tuning only):** git.git. The depths 256 and 16
were chosen on it, so it is reported as where the design was tuned, not as
evaluation evidence.

**Evaluation repositories** (`bench/setup_eval_repos.py`, pinned in
`results/eval/repos.json`):

| Repo | Condition it stresses |
|---|---|
| Linux | Merge-heavy history, large tree, sparse changes per file. Worst case for dead-branch speculation and for the no-Bloom penalty. |
| llvm-project | Linear history, very large tree, very sparse changes per file. Isolates the cost of walking commits that don't touch the file. |
| SQLite | Small tree, large core files changed very often (`vdbe.c`, `where.c`: 1,500–2,800 commits each). Best case. Should approach the xdiff ceiling. |

Each repository runs in three commit-graph states (none, plain, Bloom) via
`bench/run_matrix.py`: 9 conditions. Workloads per repository are 5 hot files
plus 12 random files stratified by size (`bench/select_workloads.py`), so the
results include typical files, not only the best case.

**Figures the paper needs:**

1. Speedup against depth per condition: the main result.
2. Mechanism against depth: queued diffs, hits, waits, misses and dead
   origins.
3. Depth × threads heatmap on one representative condition. It shows the
   axes interact without making threads a headline.
4. Thread scaling with the Amdahl ceiling: one figure.
5. Repository characteristics table: commits, merge fraction, tree files,
   and how often each workload file changes.

## Threats to validity

- One machine (Apple M4, 4 performance + 6 efficiency cores), warm caches.
- About ±15% variation between sessions on this laptop. Comparisons are only
  made within one interleaved session.
- The depth constants were tuned on git.git, which is why it is kept out of
  the evaluation set.
