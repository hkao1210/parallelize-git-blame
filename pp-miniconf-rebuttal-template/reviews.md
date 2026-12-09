# Thorough correctness verification in the report, but limited workload selection.
Reviewer 5TvX

### Review:
Summary: The paper presents Pblame, a patch to Git that parallelizes git blame by speculative lookahead to calculate diff between files. The authors evaluate Pblame on three large repositories with different histories: Linux, llvm-project, and SQLite to evaluate the trade off between the speedup by parallelizing and the wasted lookup.

The paper is clearly written and shows the negative effect of Pblame faithfully. However, it could do better to experiment on homogeneous cores and improve file choosing method.

Strengths:

- Correctness verification is complete. The report used byte-to-byte comparison and sanitizer to ensure that there are not unpredicted errors. 2.Default parameters are chosen on other repo. The paper mentions that the default parameters are chosen on git.git, not the three tested repos. 3.Using Amdahl’s law to explain the upper bound of speed up, and also honestly list some negative results of Pblame.

Weaknesses:

- File choosing method is inconsistent with the paper’s own analysis. The paper mentions that the speedup is upper bounded by 1/(1-p), where p is the share of a stock blame spent in diffs. However, the main files the authors chose are those modified most often, not those with the highest p. As mentioned in the paper, bpf_verifier.h is frequently modified but its p = 0.06 and the result with Bloom filters is slower than stock Git. On the other hand, os_win.c is from the randomly selected files, but the result is 1.75x faster with Bloom filters.
- The test machine has heterogeneous cores. The M4 laptop has P-cores and E-cores, and their performance is different. The conclusion that more than four workers add little may be unreliable, since the result that going from four to eight workers adds at most 6% may be due to the difference between P-core and E-core. The authors could test on a machine that has homogeneous cores. 3.Lack of eager baseline. Section 2.3 mentions that eager diffing would do more wasted jobs. However, the paper just uses D=1024 as a substitute for the eager method. The results on llvm-project and SQLite are less than 3% slower than the best tested depth, which shows that eager diffing may perform as well there. Therefore, we need an eager baseline to compare the results.

Questions for the authors: Major

- Could you provide the Pblame result of more files with large p?
- Could you reproduce the result on a homogeneous core multiprocessor to verify the conclusion of the little difference between 4 cores and 8 cores? 3.Could you also provide the result of eager baseline?
- Minor 4. When a developer blames a large file in a repo, it is usually cold cache, would the result be different if the experiment is done under cold cache? 5.Since the depth D only constrained the lookahead, didn’t constrain the data stored in memory. If the memory grows with the history traced back, would it trigger swap and lose efficiency? 6.The report didn’t compare Pblame with other blame implementations. Since the target of Pblame is git itself, the comparison is not very important but would help us to evaluate the efficiency of Pblame.

Rating: 8: Top 50% of accepted papers, clear accept
Confidence: 3: The reviewer is fairly confident that the evaluation is correct


# Main-Thread Analysis and Baselines Are Lacking, but Well-Motivated and Rigorously Verified
Reviewer LKfH

### Review:
Summary: Git blame is hard to parallelize because of the blame’s commit walk order. This paper proposed Pblame to parallelize it. Mainly, the main thread first looks ahead a number of commits,and gives the diff to worker threads. By replaying results in order, the output is identical to stock Git. The analysis focuses on lookahead depth. Main thread wastes too much time when a lookahead is too deep on dead branches. With Bloom filters and 4 workers, it achieves about a 1.3–1.92× speedup across different repositories.

Strengths:

- Strong motivation and clear pain points evaluation profiling.
- Detailed verification in Section 3.4.
- Clear design and correctness arguments gives complete evidence of correctness, such as sweeps over multiple configurations, Git's own blame test scripts, and ASan/TSan.
- Figure 3 well demonstrated different factors have affected speedup such as Bloom filters, depth, and repository conditions.

Weaknesses:

- Lack of time breakdown analysis of the main thread. In verifier.c, the upper bound is 4.08× but the actual speedup is only 2.40×. There’s no explanation.
- Depth is counted in commits, but workload is counted in diffs. But even one diff is produced per 100 commits, the depth is still chosen from the commit-graph state.
- Lack of baseline methods. The proposed method approximates the depth of 1024, which is close to the best result on llvm-project and SQLite about 3%.
- All tests were run on a single M4 laptop, so some conclusions may result from the test platform.

Questions for the authors:

- How is the main thread's execution time distributed under Bloom filters?
- From Q1., What causes the gap?
- When a job is still running, the main thread waits instead of continuing the lookahead. Is it for speedup or something else.
- What’s the result of other test platform?

Rating: 7: Good paper, accept
Confidence: 3: The reviewer is fairly confident that the evaluation is correct
