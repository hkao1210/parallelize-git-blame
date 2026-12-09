# Rebuttal review: Paper #37 (Pblame)

MANUAL NOTE: 
I've edited the phrasing and words manually on a decent portion of the document. 

Review of `rebuttal.tex` (as of commit `f043b3e`) against `reviews.md`, the paper
(`paper/sections/*.tex`), and the raw data behind every number. No files other than
this one were changed. Scratch scripts used for the recomputation are in the session
scratchpad and are not needed to act on this document.

**What was checked**
- Every numeric claim was recomputed from the raw JSONs:
  - `results/eval/{depth,threads,workers,grid,profile}`
  - `results/eval/eager/**`
  - `results/server/**`
- The eager semantics were checked against `results/git-threads/git-blame-threads.patch`.
- Logs were read: `results/eval/eager/run.log` and `results/server/*.out`.
- The rebuttal was rebuilt from source and the rendered page inspected.
- An independent "area chair" read checked coverage and argumentation.

---

## 0. Status after edits (2026-12-09)

`rebuttal.tex` was edited and `rebuttal.pdf` rebuilt: one page, no overfull boxes.
5TvX W2/Q2, 5TvX W3/Q3 (with Table 1) and LKfH W3/W4/Q4 were written by a human
contributor, so they received only factual fixes.

**Applied in the human-written sections (minimal):**
- **W2/Q2:**
  - "eight add nothing" became "seven or eight (beyond its four cores) nothing".
  - Added "at four workers only 1.4–2.2 CPUs are busy" as hardware-independent evidence for the main-thread claim.
  - 43% became 42%.
- **W3/Q3:**
  - "liveness never prunes" became "cannot prune the walk".
  - 3–65% became 3–64%.
  - The wrong "~265k commits" sentence now reads 464k vs 265k on `ReleaseNotes.md`, plus the `X86ISelLowering.cpp` up-front loads.
  - Added "geometric mean" to the memory range.
  - "never wins" became "gains nothing".
  - 153 outputs became 459.
- **Unchanged:** the figure, Table 1 and both captions, and LKfH W3/W4/Q4.

**Rewritten (my sections):**
- 5TvX W1/Q1, Q4, Q5 (swap, and what grows with history), Q6.
- LKfH W1/Q1/Q2: time breakdown of the 244 ms gap.
- LKfH W2: concession, path-limited, `bpf_verifier.h` example.
- LKfH Q3: the design reason from §3.4; plain state now included (11–50%).
- A one-line commitment at the top (Table 1, Figure 1, the time breakdown). The team commented it out, so it no longer appears in the PDF.
- All changed text was then rewritten in the team's voice: full sentences, "about" for estimates, no clipped fragments. Q6 was shortened to one sentence and Q5 no longer mentions eager's stall, both to fit the page.

**Resolved by the team:**
- **H1:** reviewers oenv and xcYq pose no questions and need no response. The TODO comment was removed.
- **No more experiments.** H2's ≥10-core re-run, H4's new files chosen by p, and the optional cold-cache and gitoxide runs are not planned. The "files chosen by p" promise was dropped.

**Accepted limitations:**
- **4→8 on real cores is untested.** The Xeon run still cannot test it; the text states the four-core limit and gives the CPU-busy evidence instead.
- **The LKfH breakdown is an estimate.** It is derived from differences between runs, not from direct timers. The text says "We estimate".
- **Omitted for space:** the Xeon random-file slowdown, and the "new run" note on Table 1 (it made the caption one line longer).
- **Not changed:** the figure x-axis/legend nits, the stack-recursion bug in the patch (M5), and the uncommitted Xeon scripts.

---

## 1. Bottom line

- **Most numbers are right.** About 45 numeric claims reproduce from the data, including all 18 cells of Table 1, the W1 correlation, the `verifier.c` figures and the Xeon profile ratios.
- **Factual errors, all in the eager paragraph and Q5:**
  - "~265k commits"
  - "never wins" on random files
  - "153 outputs"
  - "8.1 GB"
  - "43%" (in the Xeon paragraph)
- **Two of the four headline concerns are answered weakly.** These are what the reviewers listed first, so they matter most for the scores:
  - **5TvX W2/Q2 (homogeneous cores).** The Xeon job had only 4 physical cores. It cannot test 4→8 workers, which is exactly what the reviewer asked.
  - **LKfH W1/Q2 (the `verifier.c` gap).** The answer restates totals and does not break the gap down. Data already in the repo supports a real breakdown (§3, H3).
- **Reframed or deflected answers:** 5TvX W1/Q1 ("more files with large p"), LKfH Q3 ("for speedup or something else?"), 5TvX Q5 (swap) and Q6 (other implementations).
- **No commitments for the final paper**, and no acknowledgement that the eager result reverses §2.3 of the paper.
- **The page has room.** About 8–9 lines are free at the bottom of the right column (see the render check in §6).

---

## 2. Coverage matrix

| Reviewer item | Where answered | Addressed? | Note |
|---|---|---|---|
| 5TvX W1 / Q1: more files with large p | W1/Q1 | **No** (reframed) | No new files. Argues against choosing by p, then re-analyses the existing 15 hot files (H4). |
| 5TvX W2 / Q2: homogeneous cores, 4 vs 8 workers | W2/Q2 + Fig. 1 | **Partially** | 4 physical cores cannot test 4→8 (H2). |
| 5TvX "3." eager baseline (buried in the W2 and Q2 bullets) | W3/Q3 + Table 1 | Yes | Best new content. Contains several factual errors (H5). |
| 5TvX Q4: cold cache | Q4 | Partially | Honest; no data. Acceptable for a "minor" question. |
| 5TvX Q5: memory grows with history → swap? | Q5 | **Partially** | Never mentions swap. Omits what does grow with history. Eager shows memory stalls (H6). |
| 5TvX Q6: other blame implementations | Q6 | **No** | Non sequitur (M3). |
| LKfH W1 / Q1: main-thread time distribution with Bloom | W1/Q1/Q2 | Partially | Two buckets, one file, the second found by subtraction (H3). |
| LKfH Q2: what causes the 4.08× vs 2.40× gap | same | **No** | Counts origins and diffs; attributes no time (H3). |
| LKfH W2: depth in commits, work in diffs | W2 | Partially | Valid point, but weak argument (M2). |
| LKfH Q3: why wait instead of continuing the lookahead? Speed or something else? | Q3 | Partially | Answers *how*, not *why*. Drops the paper's own reason (M1). |
| LKfH W3: baselines | → 5TvX W3/Q3 | Yes | |
| LKfH W4 / Q4: other platform | → 5TvX W2/Q2 | Partially | Only the SQLite worker sweep was re-run, and it inherits H2's limitation. |
| Reviewers **oenv** and **xcYq** | `%% TODO` comment (rebuttal.tex line 131) | **Unknown** | Not in `reviews.md`. See H1. |

---

## 3. High priority

### H1. Confirm whether reviewers oenv and xcYq exist
`rebuttal.tex` ends with `%% TODO: Reviewers oenv and xcYq. The page is full ...`. These reviewers are not in `reviews.md`.
- If they exist on OpenReview, they currently get no response. That outranks everything below.
- Either way, delete the comment. It also says the page is full, which is no longer true (§6).

### H2. 5TvX W2/Q2: the Xeon run cannot answer the 4→8 question
**Facts** (`results/server/pblame-sweep-16712{1,2,3}.out`, build log):
- Every job ran on CPUs `0-3,72-75`. That is 4 physical cores plus their hyperthread siblings, on one NUMA node.
- With 4 workers, the main thread plus workers make 5 threads, so one core is already shared. With 8 workers there are 9 threads on 8 hardware threads and 4 cores.
- A flat 4→8 curve is therefore expected whatever the bottleneck. The M4 (9 threads on 10 cores) is actually the *stronger* 4→8 test.

**Claim-level problems**

| Rebuttal text | Data (SQLite hot files, geometric mean) | Verdict |
|---|---|---|
| "two to four workers add at most 5%" | Xeon: +1.6% / +1.7% / +4.5% (none / plain / Bloom) | True for the Xeon only |
| "saturates like the M4" | M4 2→4: +3.4% / +5.3% / **+12.2%** | Misleading |
| "eight add nothing" | Xeon 4→8: −2.6% / −1.8% / −3.6%; 4→7 similar | Slower, and oversubscribed |
| "The plateau comes from the serial main thread, not from efficiency cores" | Not supported by this hardware for 4→8 | Overclaim |
| "lower (by 10–22% at four workers)" | −10.0% / −11.8% / −21.7% | ✓ (hot files only) |
| (omitted) | On the Xeon, **random files are below 1.0× at every worker count and state**: 0.995 / 0.976 / 0.952× at 4 workers. `sqliteInt.h` with Bloom: 1.02×. | Omission a reviewer could find unfavourable |
| "with the paper's source, patch, flags, ..." | Server used gcc 15.2.0 (zlib 1.3.1); the paper used Apple clang 21. Server CFLAGS are not logged. The 7-worker driver/batch scripts are not committed. | "flags" is unverifiable; say "options" |

**Hardware-independent evidence the rebuttal could use instead:**
- **CPU use.** At 4 workers, a Xeon run keeps only **1.4–2.2 CPUs busy on average** (cpu_ms / wall, per file; 1.5–2.2 with Bloom).
  - The workers are mostly idle, so the 2→4 plateau is not caused by running out of cores.
  - That makes the Xeon's 2→4 result a fair test.
- **Waits.** With 4 workers and Bloom filters, the main thread waits on only 0.8–3.2% of needed diffs (§4, Q3 rows).

**Fix, best option first:**
1. **Re-run on enough cores, if possible before 12/10 23:59.** Each Xeon state took only 6–9 minutes (07:53 → 08:16 for all three).
   - Request at least 10 physical cores.
   - Pin one thread per core, avoiding SMT siblings (e.g. `taskset` with `0-9`).
   - This directly answers Q2.
2. **Otherwise, say so plainly and lean on the CPU-use and wait evidence.** Draft:
   > "The job had four physical cores (eight hardware threads), so it confirms the 1→2→4 shape on identical cores but cannot test 4→8. It does show the plateau is not a core shortage: at four workers the run keeps only 1.4–2.2 CPUs busy, and with Bloom filters the main thread waits on 0.8–3.2% of the diffs it needs. The workers are idle; the serial main thread is the bound."

Either way:
- Drop or explain the 7-worker point.
- Mention the random-file result in one clause.
- Cut the profiling explanation of *why* the Xeon is slower (about 6 lines) to one sentence. No one asked for it, and it uses the space H2–H4 need.

### H3. LKfH W1/Q1/Q2: decompose the `verifier.c` gap
The rebuttal's numbers are all correct:

| Figure | Value | Source |
|---|---|---|
| Wall time | 588 ms (587.7) | `depth/linux_bloom.json`, default-depth row |
| Stock time | 1,406 ms | `bounds.csv` |
| Stock time outside xdiff | 344 ms, so the bound is 4.08× | `bounds.csv` |
| Lookahead | 351 ms (351.2) | depth sweep |
| Rest of main loop | 237 ms | 588 − 351 (subtraction) |
| Dead origins | 47% of 65,260 (46.7%) | counters |

They still don't answer "what causes the gap", for two reasons:
- The 351 ms lookahead *includes work stock Git also does on its main thread*: `find_origin` (106 ms in stock), blob reads (94 ms) and commit parsing (18 ms). So 351 > 344 is not "overhead" as it reads.
- Origin and diff counts are not times. With Bloom filters, a dead origin is mostly a filter lookup.

**A real breakdown can be estimated from data already in the repo:**

| Component of the 244 ms gap (588 − 344) | Estimate | Evidence |
|---|---|---|
| Dead-branch lookahead steps (incl. reading versions for unused diffs) | **≈ 90–100 ms** | Lookahead time grows 261→348 ms (depth sweep) and 273→368 ms (grid) when depth goes 8→256. Dead origins go 2,718 → 30,457, about 3.2 µs each, so 30.5k dead ≈ 95 ms. |
| Waiting for diffs a worker is still computing | **≈ 65–77 ms** | Going 4→8 workers at the same depth cuts `verifier.c` from 586→521 ms (threads sweep; waits 82→28) and 611→534 ms (grid; waits 76→30). Lookahead time is unchanged (~370 ms). |
| Remaining queue, pin and replay bookkeeping, cache effects | **≈ 70–90 ms** | Remainder |

These are estimates from differences between runs, not direct timers. Label them as such, or add a wait timer to the trace counters if there is time to re-run.

Draft:
> "The main thread is the critical path: 588 ms, against the 344 ms of stock's work outside xdiff that the bound assumes. The lookahead's 351 ms includes `find_origin` and version reads that stock also does (≈220 ms). The extra ≈244 ms is roughly ≈95 ms expanding origins that die (47% of 65,260, ≈3 µs each; from the depth sweep), ≈70 ms waiting for diffs still running (eight workers remove it: 586→521 ms), and ≈80 ms queueing, pinning and replay."

Also fix: "21% of the 2,746 diffs go unused". It is 594 / 2,746 = **21.6%, so "22%"**.

### H4. 5TvX W1/Q1: "more files with large p" is not provided
The numbers are correct:
- Spearman ρ = **0.946** over 30 conditions.
- All 12 conditions with p ≥ 0.5 reach **1.474–2.401×**.
- All 7 with p < 0.1 reach **0.855–1.028×**.

Problems:
- **The 30 conditions** are the 15 hot files × {none, Bloom}. The plain state was never profiled, so each file counts twice, and the correlation is in-sample. Per state, ρ = 0.93 (none) and 0.88 (Bloom).
- **"p comes from profiling, so choosing by it would select on the outcome" is a weak argument.**
  - p is a property of stock Git; the outcome is Pblame's speedup.
  - Selecting by a measurable predictor is legitimate. The paper's own conclusion proposes such a rule ("blames over about a second").
  - The better reason: users see how often a file changes, not p, and choosing by change count exposes losers like `bpf_verifier.h`.
- **The reviewer's own example is unused.** 5TvX cites `os_win.c` (a random file, 1.75×). Random files were never profiled, so the rebuttal cannot give its p.

**Fix:**
1. If possible, profile the 36 random files with `bench/profile_eval.py`. The Xeon profiled 5 SQLite files in 2 states in about 81 s, so this is minutes except for the slow llvm-project files. Then report the random files with p ≥ 0.5 and their speedups. That is literally "more files with large p".
   - Alternatively, profile SQLite's top-k files by p and run the default configuration on them.
   - Note: the benchmark repos (`.bench-workloads-eval`) are not on this machine. The eager logs show the runs were done on a teammate's laptop.
2. At minimum, reword. Draft:
   > "p is a property of stock Git, so it is a fair criterion; we chose by change count because that is what a user sees, and it exposes files where Pblame loses (`bpf_verifier.h`). Across the 15 hot files in two states, speedup tracks p (Spearman ρ = 0.95) ... The random `os_win.c` (1.75×) fits the same pattern. The final version will add files selected by p."

### H5. Eager paragraph (W3/Q3): factual corrections
The table and the core conclusion are correct:
- All 18 cells reproduce.
- The default beats eager on geometric mean in all nine conditions.
- D = 1024 also beats eager in all nine (by 3.8–65.2%).

These sentences need fixing:

| Rebuttal text | Data | Fix |
|---|---|---|
| "it walks up to ∼265k commits, though blame stops long before the root" | **Wrong.** Eager walks **464k** steps on `ReleaseNotes.md` and **583k** on `X86ISelLowering.cpp`. 265k is the *default-depth* walk on `ReleaseNotes.md`. "Stops long before the root" holds only for `ReleaseNotes.md` (199,537 dead). On the other 4 llvm hot files, eager and default walk identical counts with 0 dead. | "on `ReleaseNotes.md` it walks 464k commits where blame needs 265k, and on `X86ISelLowering.cpp` it loads all ~10k versions at once" |
| llvm-project eager slower than stock (0.75 / 0.81 / 0.78) | ✓, but driven by one file. `X86ISelLowering.cpp` runs at 0.27–0.37× with memory stalls (wall time 1.8–2.4× CPU time; 3 runs each). Without it, eager's llvm geometric means are 0.94 / 0.98 / 1.02. | Mention the file. It is the more convincing argument anyway: memory. |
| "by 3–65%" | Unrounded: 2.5% (SQLite plain) to 64.0% (llvm Bloom). The low end is within the paper's stated 3% run-to-run noise. | "3–64%" and "ties or beats" (or "beats by up to 64%") |
| "On random files it never wins" | **Wrong for llvm-project.** Eager is ahead by 1.9% / 1.4% / 0.4% (none / plain / Bloom), within noise. Per file, eager wins 50 of 108 random workloads. | "On random files eager gains nothing: within 2% of the default on SQLite and llvm-project, ..." |
| "7–15% slower on Linux" | ✓ (−15.2% / −13.3% / −7.2%). This uses 1 − e/d, while "3–65%" uses d/e − 1. | Use one convention, or say "lower speedup" |
| "It needs 2.0–4.0× stock Git's memory (default: 1.1–1.2×)" | ✓ as hot-file geometric means (2.05–3.98; 1.05–1.22). Per file, eager ranges 1.14–7.18×. | Say "geometric mean" (see H6) |
| "All 153 outputs were byte-identical" | True, but the count is wrong. There are 153 workloads × 3 patched configurations = **459** outputs. A mismatch raises `SystemExit("OUTPUT MISMATCH")` and leaves no JSON, so all 459 matched. Only one traced run per configuration is checked; that is the same method as the paper. | "All 459 outputs (153 workloads × 3 depths) matched stock byte for byte" |
| "liveness never prunes" | Dead-marking still runs and frees versions (199,537 dead on `ReleaseNotes.md`). It just cannot prune the walk, which has already happened. | "liveness cannot prune the walk" |
| "the first lookahead step walks the whole history" | Approximate. The lookahead stops at renames, and the main loop picks up from there. | Fine for a rebuttal; optionally "up to the first rename" |

Also:
- **§2.3 is reversed silently.** The paper says D = 1024 "comes closest" to eager and that eager "might do as well". "which is thus no stand-in" reverses this without saying the paper was wrong. Make it explicit and commit to the fix, e.g.:
  > "This corrects §2.3: D=1024 overstated eager; Table 1 will replace that paragraph."
- **Table 1's default column is a new run** but isn't labelled as one. 5 of 9 cells differ from the paper's Table 3 (Linux Bloom 1.77 vs 1.72, SQLite Bloom 1.95 vs 1.92, Linux none 1.40 vs 1.38, llvm Bloom 1.29 vs 1.30, SQLite none 1.40 vs 1.41). Add "(new run; defaults within 3% of Table 3)" to the caption.

### H6. 5TvX Q5: answer the swap question, and say what grows
- **"Versions loaded by the lookahead are freed when their origin dies; finished diffs are kept as small hunk lists."**
  - Correct per the patch: `prefetch_mark_dead` frees them, and hunk arrays stay in `pf->jobs` until `prefetch_stop`.
  - Incomplete: it omits what paper §3.5 says actually grows with history. The lookahead **keeps a reference to every origin it touches until blame ends** (583,106 for `X86ISelLowering.cpp`). That is precisely the reviewer's concern, and the rebuttal reads more favourably than the paper.
- **"At the default depth, peak memory was at most 1.5 GB (1.10× stock)"**
  - ✓: 1,529 MiB, `X86ISelLowering.cpp` without a commit-graph, 1.098×.
  - "1.10×" is not the maximum *ratio*. The highest is 1.34× (SQLite `where.c`, Bloom), so the parenthetical can mislead.
- **"eager reached 8.1 GB (7.2×) on the same file"**
  - **The units are wrong.** The value is 8,056 MiB = **7.9 GiB / 8.4 GB**. The ratio 7.18× is correct.
  - "Same file" is true, but it is the Bloom state. In the same no-graph state, eager peaked at 6,760 MiB (4.86×).
- **Swap is never answered.** Swap wasn't measured, but the eager `X86ISelLowering.cpp` runs show clear memory stalls on the 16 GB laptop:
  - wall/CPU = 2.42 / 1.78 / 2.24, against 0.44–0.78 at the default;
  - run spread of 1.46–1.73×;
  - lookahead time of 95.6 s against 10.2 s for an *identical* walk.

  Draft:
  > "Yes: the lookahead keeps every origin it touches and each diff's hunk list until blame ends (§3.5), so memory grows with the history walked; file versions, the large part, are bounded by D. At the default, the largest peak was 1.5 GB (1.10×, `X86ISelLowering.cpp`, 583k origins) on a 16 GB laptop, far from swapping (hot files: 1.05–1.22×). Eager, which loads every version up front, reached 7.9 GB and stalled (wall time 2.2× CPU time)."

### H7. Commit to changes in the final version
The rebuttal never says what will change. Reviewers and the area chair look for this, and the page has room.

Draft final line:
> "Final version: eager baseline (Table 1) replacing §2.3's estimate; Xeon results; the main-thread breakdown; files selected by p; memory and waiting explanations in §3.5/§3.4; cold cache under threats to validity."

---

## 4. Medium priority

### M1. LKfH Q3 (waiting): give the reason, which is in the paper
- The reviewer asked "Is it for speedup or something else". Paper §3.4 gives the reason: waiting "keeps the lookahead independent of worker timing". The rebuttal omits it.
- The data backs it up. The lookahead's counters (submitted, new_origins, dead, lookahead_steps) are **identical across all runs** of `verifier.c`: 2,746 / 65,260 / 30,457 / 66,336 in the depth, threads, workers, grid and eager runs. Behaviour is deterministic and reproducible.
- "It cannot skip ahead, since the next step depends on that diff" describes the *main loop*, not the lookahead the reviewer asked about.
- Also, at a wait the lookahead has normally already filled its D budget. Continuing would mean a timing-dependent depth.
- **Numbers:** "0.8–3.2%" (Bloom) and "11–45%" (none) ✓, as per-repo aggregates over hot files at the default depth with 4 workers. Bloom: SQLite 0.8, llvm 2.3, Linux 3.2. None: SQLite 11.3, Linux 14.4, llvm 45.0.
  - **Omitted:** the plain state is worse, at 20.4 / 20.7 / 49.6%. Say "11–50% without Bloom filters".
- Draft:
  > "Not for speed: it keeps the lookahead independent of worker timing, so its work is deterministic (identical counters in every run) and at a wait it has already filled its D-commit budget. Waits are rare with Bloom filters (0.8–3.2% of needed diffs) but reach 11–50% without them, mostly on llvm-project, where a deeper lookahead already gains 5–12% (§4.4); using wait time adaptively belongs to adaptive depth (§6)."

### M2. LKfH W2 (depth in commits)
- **"a full tree diff without Bloom filters" contradicts §2.1.** `find_origin`'s tree diff is path-limited. Use "a path-limited tree diff".
- **"A diff budget would leave the walk unbounded; eager shows the cost" is a straw man.** Eager has no budget at all. A diff target under a commit cap is bounded.
- **The example backfires.** At 67 commits per diff (✓: 264,837 / 3,953 = 67.0, default run), a budget of 16–18 diffs walks about 1,100–1,200 commits, roughly D = 1024. The paper finds D = 1024 within 0.5% of the best on llvm-project, and the best depth without Bloom filters there.
- The stronger example: `bpf_verifier.h` (about 100 steps per diff; 0.52× at D = 1024 without a commit-graph).
- **The reviewer's second clause is not acknowledged:** depth is chosen from the commit-graph state, not from the file's diff density. Concede it and point to adaptive depth.
- Draft:
  > "Agreed that neither unit suffices alone. We cap commits because every step costs main-thread time (a filter lookup or a path-limited tree diff) whether or not it yields a diff; files with sparse diffs on merge-heavy histories pay for it (`bpf_verifier.h`, ~100 steps per diff, 0.52× at D=1024 without a commit-graph). A diff target under a commit cap, set per file at run time, is our adaptive-depth plan (§6)."

### M3. 5TvX Q6 (other implementations) is a non sequitur
"Pblame must match Git's output byte for byte, so we compared only against stock Git": matching output does not prevent timing another tool. Better:
> "We did not time libgit2, JGit or gitoxide. Their diff heuristics and options differ, so their times would not isolate the effect of parallelism, and each walks serially, so the lookahead applies to them too."

Optionally add one data point, e.g. `gix blame` on the SQLite hot files.

### M4. Xeon profiling sentence: small numeric and method issues
If this sentence is kept rather than cut (H2):

| Claim | Recomputed | Verdict |
|---|---|---|
| File-version reads 3.8× slower; xdiff 2.0× | 3.75×; 2.02× (sums over 5 files, Bloom) | ✓ |
| p 61% → 51%; bound 2.53 → 2.05×; −19% | 60.55% → 51.24%; 2.535 → 2.051; −19.1% (pooled: Σ(diff − chunk_cb) / Σ wall_stock) | ✓, but this is a pooled bound that appears nowhere in the paper. Say "pooled over the five files". |
| "measured −22%" | −21.7% is the *geometric mean*. Pooled is −24.2%; geometric mean of caps is −16.7%. | Mixes averaging methods. The conclusion (the drop in p explains about 77–79% of the loss) holds either way. |
| Without a commit-graph "43% vs. 41%" | **42.5% vs. 40.7%** with the same method | **Write "42% vs. 41%"** |
| Lookahead "67% vs. 60% of stock time" | Per-file mean 67.0 / 59.7%; ratio of sums 69.3 / 60.0% | ✓ (different aggregation from p). The lookahead time includes `fill_origin_blob`, so this is the same decompression cause, not a separate one. |

### M5. The eager run needed a larger stack, and the first attempt crashed
- `run.log` line 258ff: the first invocation died with **SIGSEGV** on llvm-project `ReleaseNotes.md` (eager, no commit-graph).
- The cause is recursion in `prefetch_mark_dead` / `prefetch_child_resolved`: one frame per origin in a dead chain, about 199.5k under eager.
- `run_eager.py` documents `ulimit -s 65520`, but:
  - the 30 SQLite/Linux hot JSONs ran in the first invocation, apparently at the default 8 MiB stack, with the rest at 64 MiB. Timing impact is negligible.
  - the committed `run_eager.py` loop does not match what was run (invocation 2 ended "all done" after hot files only), so the script changed between invocations.
  - its docstring says "~265k origins"; the dead chain is about 200k.
- **For the rebuttal:** "same binary" is true. A short note such as "(with a larger stack)" is optional.
- **For the camera-ready / patch:** this is a latent robustness bug. It is reachable through `GIT_TEST_BLAME_LOOKAHEAD`, or by any future larger or adaptive depth. Make the two functions iterative.

### M6. Terminology
- **Commit-graph state names.** Table 1 and Fig. 1 use "No graph / Graph"; the paper uses none / plain / Bloom. "Graph" is ambiguous, since the Bloom state also has a commit-graph. Use the paper's names.
- **Memory figures.** "2.0–4.0×" (geometric mean) and "7.2×" (single-file maximum, a different state) appear without labels. Label both.

---

## 5. Low priority

- **Fig. 1 x-axis.** "0 = stock code path" conflicts with the paper's `--threads` semantics (0 = one per CPU; stock = `--threads=1`). Label that tick "stock", as paper Fig. 4 does.
- **Fig. 1 legibility.** The none and plain lines overlap almost completely on both machines, so the blue lines are barely visible. The 7-worker Xeon point has no M4 counterpart and is unexplained.
- **Fig. 1 caption.** Add "eight hardware threads".
- **Verified fine:**
  - The figure is byte-identical to `results/server/fig_hardware.pdf`.
  - It plots the same M4 data as paper Fig. 4 (`eval_threads.pdf` ≡ `fig_workers.pdf`, from `results/eval/workers`).
  - Default depth is correct (16 / 16 / 256).
  - Text is about 8 pt (figure 240.7 pt wide against a 240.9 pt column).
- **Q4 (cold cache).** Optional nuance: the lookahead also reads objects on dead branches that stock never reads, so on merge-heavy Linux a cold cache could cost Pblame extra I/O, beyond the lower p. A quick `sudo purge` run on the SQLite hot files would turn the prediction into data.
- **Personal paths.** `results/eval/eager/run.log` contains `/Users/daniel/...`. This doesn't matter for the PDF; it does if the repo is shared anonymously, since an earlier commit stripped personal paths. Every line in that log is also duplicated (cosmetic).
- **Reproducibility.** The Xeon batch, build and driver scripts (7-worker setting, CFLAGS) are not committed.

---

## 6. Format and rules compliance

| Rule | Status |
|---|---|
| Exactly one page | ✓. Rebuilt from the current `rebuttal.tex`: 1 page. About 8–9 lines free at the bottom of the right column. |
| No format changes (`\vspace`, `\small`, spacing) | ✓. None in the body. |
| Caption ≥ 9 pt, figure/table text ≥ 8 pt | ✓. acmart captions; figure text 8 pt at natural size. |
| Anonymous | ✓. "Anonymous Author(s)". PDF metadata has title only, no author. No identifying text. |
| No external links | ✓ |
| New results only in response to reviews | ✓ |
| LaTeX warnings | Harmless: "image without description" (could add `\Description{...}` for accessibility) and a `\balance` note. |

---

## 7. Space budget for the fixes

Free now: about 8–9 lines. Suggested trade-offs:

- **Cut (about 5 lines):** the Xeon "why it is slower" profiling explanation, down to one clause (H2, M4).
- **Tighten (about 2 lines):** the eager definition.
- **Add (about 5 lines):** the H3 time breakdown, replacing the current totals and counts.
- **Add (about 2 lines):** the hardware-independent evidence in H2.
- **Add (about 2 lines):** the H7 "Final version" line.
- **Net change of roughly zero:** the wording changes in H4–H6 and M1–M3.

If space is still short, Fig. 1 could become a three-row table of 1/2/4/8 workers per machine. However, a figure is persuasive for the "homogeneous cores" question, so cut text first.

---

## 8. Claim-by-claim verification log

✓ = reproduces from raw data; ~ = right, with a caveat; ✗ = wrong.

**5TvX W1/Q1**
- ✓ ρ = 0.95: 0.946, from `results/eval/figures/bounds.csv` (15 hot files × none/Bloom).
- ✓ 12 conditions with p ≥ 0.5 at 1.47–2.40×: 1.474–2.401.
- ✓ 7 conditions with p < 0.1 at 0.86–1.03×: 0.855–1.028.

**5TvX W2/Q2** (`results/server/*`, `results/eval/{workers,profile}`)
- ✓ compare.csv reproduces exactly (54 rows).
- ~ Four physical cores per job: true, but the key limitation (H2).
- ~ 2→4 adds at most 5%: Xeon only; the M4 gains up to 12%.
- ~ Eight add nothing: 4→8 is actually −2 to −4%.
- ✓ 10–22% lower: 10.0 / 11.8 / 21.7%.
- ✓ 3.8× and 2.0×: 3.75 and 2.02.
- ✓ 61% → 51%, 2.53 → 2.05, −19% (pooled).
- ~ Measured −22%: a geometric mean, compared against a pooled bound.
- ✗ 43% vs 41%: should be 42% vs 41%.
- ✓ 67% vs 60% (per-file mean).
- ✓ Output checks: 306 patched configurations; a mismatch aborts the run.
- ✓ Same workloads (17 files, pinned `7177fbb`) and 7 repeats.
- ~ Same flags: gcc vs Apple clang; CFLAGS not logged.

**5TvX W3/Q3 and Table 1** (`results/eval/eager/**`)
- ✓ All 18 table cells.
- ✓ D = 1024 beats eager in all nine conditions.
- ~ 3–65%: 2.5–64.0% unrounded.
- ✗ ~265k commits: eager walks 464k and 583k.
- ~ Stops long before the root: only on `ReleaseNotes.md`.
- ✓ 2.0–4.0× and 1.1–1.2× memory (geometric means).
- ✗ "never wins" on random files: llvm-project +0.4 to +1.9%.
- ✓ Within 2%; Linux 7–15%.
- ~ 153 outputs: the right count is 459; all matched.

**5TvX Q5**
- ✓ At most 1.5 GB (1,529 MiB).
- ~ (1.10×): the maximum ratio is 1.34×.
- ✗ 8.1 GB: it is 7.9 GiB / 8.4 GB.
- ✓ 7.2× (7.18).
- ~ "Same file": true, but a different state.

**LKfH W1/Q1/Q2** (`results/eval/depth/linux_bloom.json`, `bounds.csv`)
- ✓ 588 ms; 1,406 ms; 344 ms; 4.08×.
- ✓ 351 ms; 237 ms (by subtraction).
- ✓ 47% of 65,260 origins.
- ✓ 2,746 diffs queued.
- ~ 21% unused: 21.6%, so 22%.

**LKfH W2**
- ✓ One diff per ~67 commits: 67.0, from the default-depth run.

**LKfH Q3**
- ✓ 0.8–3.2% with Bloom filters.
- ✓ 11–45% without a commit-graph.
- ~ The plain state (20–50%) is omitted.
