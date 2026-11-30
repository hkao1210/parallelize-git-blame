# Which steps of `git blame` can run in parallel (2026-11-29)

Stock `git blame` (Git v2.54.0) broken into the steps it actually runs, in
order, with how much of its wall time each takes and whether it could be
multithreaded. Times come from a Git built from source with phase timers
(`results/git-profile/git-blame-profiling.patch`). That build's output is
byte-identical to Apple's Git, and its timing matches the uninstrumented build
within noise. Measured on Apple M4 (4 performance + 6 efficiency cores), warm
caches, `--porcelain` output to `/dev/null`.

Three representative cases (share of wall time):

- **Small:** zlib `deflate.c`, 128-commit linear history: 20 ms total.
- **Large:** git.git `diff.c` at HEAD (1,713 commits touch it), fresh clone, no commit-graph: 1,222 ms.
- **Large + CG:** the same blame after `git commit-graph write --reachable --changed-paths`: 646 ms.

## Step by step

| # | Step | Where in Git | What it does | Small | Large | Large + CG | Parallelizable? |
|---|---|---|---|---:|---:|---:|---|
| 1 | Process start and repository setup | `git.c`, `setup.c` | exec, dynamic loading, find the repo, read config | ~37% | ~2% | ~1% | **No.** One-time fixed cost (~4–7 ms). Only a long-running server process would avoid it. |
| 2 | Option and revision parsing | `cmd_blame` → `setup_revisions`, `find_single_final` | Parse arguments, resolve the starting commit | 8% | <1% | <1% | **No.** Tiny and inherently sequential. |
| 3 | Scoreboard setup | `setup_scoreboard`, `prepare_lines`, `setup_blame_bloom_data` | Read the final file version, index its line starts, create one blame entry covering every line, load Bloom filters | 3% | <1% | 1% | **No.** One blob read; not worth it. |
| 4 | Pick the next commit | `assign_blame` → `prio_queue_get` | Pop the newest commit that still has unattributed lines | (in 11) | (in 11) | (in 11) | **No.** The order defines blame's results; must stay sequential. |
| 5 | Parse commit objects | `repo_parse_commit` | Read each commit and its parents (inflating them without a commit-graph) | 4% | 16% | 2% | **Partly.** Upcoming parents are known, so they could be parsed ahead. A commit-graph already makes this nearly free. |
| 6 | Find the file in each parent | `find_origin` → Bloom check (`maybe_changed_path`, first parent only), else `diff_tree_oid` + `diffcore_std` limited to the path | Decide whether the parent has the same blob, a different blob, or no file (renames are tried next, via `find_rename`) | 7% | 33% | 14% | **Yes in principle, hard in practice.** Each (commit, parent) lookup is read-only and independent, but it would need speculative lookahead along the commit queue and threaded object reads. The Bloom filters already skip most of the work. |
| 7 | Unchanged-blob shortcut | `pass_whole_blame` | Parent has the identical blob: hand all lines over, no diff | (in 11) | (in 11) | (in 11) | **No.** Cheap bookkeeping. |
| 8 | Read the two file versions | `fill_origin_blob` → `odb_read_object` | Inflate and resolve delta chains for parent and child blobs | 5% | 4% | 6% | **Yes.** Independent per blob. Git already supports reading objects from threads behind a lock (used by `git grep`), though delta-cache contention would need checking. |
| 9 | **Diff parent vs. child** | `diff_hunks` → `xdi_diff` (Myers, indent heuristic, zero context) | Compute which lines changed between the two blobs | **26%** | **39%** | **67%** | **Yes: the best candidate.** A pure function of two buffers with no shared state. Diffs for upcoming pairs can be computed ahead on worker threads and consumed in order. Cost: wasted work if blame finishes before reaching them. |
| 10 | Split and pass blame entries | `blame_chunk_cb` → `blame_chunk`, `queue_blames` | Use each hunk to split blame entries; pass unchanged lines to the parent; queue the parent | 0% | 0% | 0% | **No.** Mutates the shared scoreboard in order. Negligible anyway (≤3 ms). |
| 11 | Other loop bookkeeping | `assign_blame`, `pass_blame` | Origin refcounts, suspect lists, steps 4 and 7 | ~0% | 5% | 6% | **No.** |
| 12 | *(optional)* `-M` / `-C` move and copy detection | `find_move_in_parent`, `find_copy_in_parent` | Extra diffs against the same or other files to find moved/copied lines | — | — | — | **Likely yes.** Many independent extra diffs. Not measured (off by default). |
| 13 | *(optional)* `--ignore-rev` fuzzy matching | `guess_line_blames`, fingerprints | Guess where lines of ignored commits came from | — | — | — | **Partly.** Not measured. |
| 14 | Sort and coalesce | `blame_sort_final`, `blame_coalesce` | Order entries by final line; merge adjacent ones | 0% | 0% | 0% | **No need.** |
| 15 | Output | `output` → `emit_porcelain` / `emit_other`, `get_commit_info` | Look up commit metadata, format and write every line | 12% | 1% | 2% | **Partly.** Lines could be formatted in chunks in parallel, but writing is ordered. Can reach 29–44% on 12,000-line files (generated workloads), where it is the next target after diffs. |

Shares are medians of separate runs and need not sum to exactly 100%. Step 1
is total wall time minus time inside `cmd_blame`, so it is noisy (±30 ms) on
the large blames. Steps 4, 7 and 11 are not timed individually; together they
are the part of the main loop left over after steps 5, 6, 8, 9 and 10.

## What threading could buy (Amdahl's-law ceilings)

| Case | Wall | Diffs + blobs (steps 8–9) | 8 threads | Ceiling | + walk (steps 5–6) | 8 threads | Ceiling |
|---|---:|---:|---:|---:|---:|---:|---:|
| zlib `deflate.c`, 128 commits | 20 ms | 31% | 1.37× | 1.45× | 42% | 1.57× | 1.71× |
| 12,000-line generated file | 28 ms | 35% | 1.44× | 1.53× | 36% | 1.46× | 1.57× |
| zlib `zlib.h`, full history | 59 ms | 45% | 1.64× | 1.81× | 75% | 2.90× | 3.97× |
| same, with commit-graph | 46 ms | 57% | 1.99× | 2.31× | 69% | 2.51× | 3.20× |
| git.git `diff.c` | 1,222 ms | 42% | 1.59× | 1.74× | 91% | 4.88× | 10.95× |
| git.git `diff.c`, with commit-graph | 646 ms | 73% | **2.78×** | 3.74× | 90% | 4.62× | 9.59× |
| git.git `sequencer.c`, with commit-graph | 520 ms | 69% | **2.51×** | 3.19× | 89% | 4.49× | 8.94× |
| git.git `read-cache.c`, with commit-graph | 373 ms | 41% | 1.57× | 1.70× | 88% | 4.38× | 8.48× |

These assume perfect parallelism with no overhead. Real results will be lower,
especially past the M4's 4 performance cores. All cases and raw numbers:
`results/git-profile/`.

## Conclusions

1. **Short blames are not worth threading.** Under ~60 ms, fixed costs (steps
   1–3) and output dominate. Threading diffs gives at most 1.15–1.6× at 8 threads.
2. **The commit-graph is a bigger win than threads.** Without one, the commit
   walk (steps 5–6) is 50–73% of large blames, and diff threading buys at most
   1.15–1.6×. Writing a commit-graph with changed-path Bloom filters, an existing
   serial optimization, sped up the git.git blames 1.9–3.2× on its own.
3. **Where threading pays off: diffs (step 9, with step 8) on long-history files
   in repos with a commit-graph.** Diffs are 41–73% of the time there and are
   independent, so computing them ahead on worker threads is the natural, low-risk
   design: est. 1.6–2.8× at 8 threads.
4. **Threading the walk (steps 5–6) raises the ceiling to ~4.4–5.8× but is much
   harder.** It needs speculative per-commit lookups over Git's mostly
   single-threaded object store.

**Follow-up:** step 9 has now been implemented inside Git as
`git blame --threads=<n>`. Measured: 1.75–1.78× on the long commit-graph
cases, 73–88% of the xdiff-only ceiling. See
[git-blame-threads.md](git-blame-threads.md).

## Reproduce

```sh
git clone --depth 1 --branch v2.54.0 https://github.com/git/git.git git-src
cp -R git-src git-prof && patch -d git-prof -p1 < results/git-profile/git-blame-profiling.patch
# build both (macOS here also needed SDKROOT=.../SDKs/MacOSX.sdk):
make -C git-src -j10 NO_GETTEXT=1 NO_OPENSSL=1 NO_CURL=1 NO_EXPAT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 CFLAGS="-O2 -g" git
make -C git-prof -j10 NO_GETTEXT=1 NO_OPENSSL=1 NO_CURL=1 NO_EXPAT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 CFLAGS="-O2 -g" git
python3 -m bench.git_blame_profile WORKLOADS.json git-src/git git-prof/git out.json --repeats 15
python3 -m bench.git_blame_amdahl out.json
```

The workload files in `results/git-profile/` record the exact repositories,
revisions and paths (git.git HEAD: `gitgit-revision.txt`). Their `repo` paths
point at a temporary directory and must be edited for a new machine.
