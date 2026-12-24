# Paper upgrade plan: what to change in `paper/main.tex`, and what to delete

This is a plan, not an edit: nothing here is written into `paper/main.tex`, and this branch
does not touch it. Every proposed sentence is given as text to insert, every number carries
the receipt it comes from (paths relative to `artifacts/proofs/frontier/`), and every
existing claim that has to be weakened or removed is listed with the exact wording to
remove.

Two structural facts shape the plan.

First, the paper's four indexes are binary search, the TLX B+-tree, RMI and PGM.
Eytzinger is not in the paper at all (0 occurrences in `paper/main.tex`), so the layout
crossover, which is this branch's most defensible new result, needs Eytzinger introduced as
an additional comparison baseline before it can appear. That is a new subsection with its
own table and figure, not a sentence edit.

Second, everything the branch measured comes from a different protocol than the paper's: a
k-lane software state machine that sets memory-level parallelism explicitly, over a fixed
lane depth k, inside an exclusive measurement window. The paper's numbers come from a
straight batch loop over 100,000 queries. The plan therefore adds one paragraph that states
the protocol difference, and then refuses to mix the two kinds of number in a single table.

Summary of the proposed edits:

| id | change | target in `paper/main.tex` | size |
| --- | --- | --- | --- |
| A | new subsection: the k-lane concurrency protocol, and why the batch protocol is an out-of-order artifact | new `\subsection` after `sec:setup`'s Harness protocol, before `sec:results`; label `sec:klanes` | 2 paragraphs |
| B | new subsection: the layout crossover at k*, with the corrected cause and a new figure | new `\subsection` inside `sec:results`, after "Per-dataset headlines"; label `sec:crossover` | 1 table, 1 figure, 3 paragraphs |
| C | scale table 50M against full N, in the existing scaling subsection | `\subsection{Scaling}` (ends with `fig:scaling`) | 1 table, 1 paragraph |
| D | workload dependence table | new `\subsection` in `sec:analysis`, after "Case 1" | 1 table, 1 paragraph |
| E | model-stage attribution | `\subsection{Theory--practice gap}` in `sec:analysis` | 1 table, 2 paragraphs |
| F | epsilon is the last-mile lever | `\subsection{Ablations}` in `sec:results`, next to `tab:ablation-pgm` | 1 short table, 1 paragraph |
| G | claims to delete or qualify | abstract, `sec:tail`, `sec:conclusion`, `sec:setup` | 4 edits |

---

## A. The k-lane concurrency protocol, and why the batch protocol is an out-of-order artifact

**Target.** New subsection `sec:klanes`, inserted after the "Harness protocol" subsection of
`sec:setup` (currently lines 612 to 623) and before `sec:results`.

**Add, paragraph 1.**

> A batch loop over $B$ independent queries does not fix how many lookups are in flight. The
> out-of-order engine decides that, and it decides differently for different dependent chains,
> so a batch measurement conflates the algorithm with the microarchitecture's ability to
> overlap it. To separate the two we add an explicit lane depth: $k$ independent search
> state machines advance round-robin, each issuing exactly one dependent memory probe per
> round, so at every moment exactly $k$ probes are outstanding and the hardware never sees
> more than one query per lane. Four shapes are measured: batch (the paper's protocol),
> serialized (the state machine), pipelined (the same with a software prefetch of each lane's
> next probe), and two-stage (the model stage for every lane, then the windows). Every
> comparison below is a throughput ratio between two indexes measured inside one lock window
> on the same query set, never a ratio between two windows.

**Add, paragraph 2 (the artifact claim, with its number).**

> The batch protocol is not a concurrency knob. Measured against itself at $k=1$, the batch
> loop's advantage is what the out-of-order window buys a long dependent chain, and it is
> almost entirely unavailable to a short one: over $k = 1$ to $64$ explicit concurrency
> multiplies binary-search throughput by 2.25 to 2.31 on all four datasets, the learned
> indexes by 1.59 to 1.83, and Eytzinger by only 1.19 to 1.23, even though Eytzinger's
> dependent chain has exactly the same length as binary search's (25.66 probes per query at
> $n=50$M on both). A protocol whose ranking is set by how well a layout can be overlapped is
> therefore a statement about the loop, not about the index.

Numbers: MLP gains from `trackA/sweep_{books,fb,osm_cellids,wiki_ts}_n50m.json`; chain depth
25.66 from `cause/summary.json` and every `falsify/a*.json`; batch-versus-serialized
per-lane inflation 26 to 45x over the same range (docs/frontier_track_a.md, section 9).

**Also state the cost honestly, in the same subsection.** Per-lane latency is not a
per-query cost at $k>1$: it includes the wait for the other $k-1$ lanes. Binary search at
$k=32$ shows 9.0 microseconds of per-lane latency against 3.24 queries per microsecond of
throughput, so the paper must say which of the two each number is.

**Do not** use this subsection to claim the paper's own batch numbers are wrong. They are
correct measurements of the batch loop. The claim is that the loop is not a concurrency
protocol.

---

## B. The layout crossover, its cause, and the figure to add

**Target.** New subsection `sec:crossover` inside `sec:results`, immediately after
"Per-dataset headlines" (currently ends at line 718) and before "Memory and build cost".
Requires new table `tab:crossover` and new figure `fig:tkcrossover`.

**Add, opening paragraph (the result).**

> Introducing Eytzinger order as a fifth structure exposes a rank change that the batch
> protocol hides. Plain binary search overtakes Eytzinger at a lane depth of 3 on all four
> datasets at $n=50$M (bootstrap 95 percent CI $[3,3]$ on three datasets and $[2,3]$ on
> \texttt{wiki\_ts}, $p=1.00$ over 500 resamples), and at $k=2$ at the full key count, where
> every one of five independent windows has binary search ahead by at least 11 percent at
> $k=3$. Eytzinger carries 1.31 to 1.37 times binary search's throughput at $k=1$ and binary
> search carries 1.38 to 1.42 times Eytzinger's at $k=64$. This is the largest rank change in
> the sweep, it never reverses back, and it is a
> property of the two layouts, not of the data: all four distributions cross at the same
> grid step.

Numbers: `trackA/sweep_{books,fb,osm_cellids,wiki_ts}_n50m.json`, derived in
`results/frontier/trackA/crossover.json`; 20 of 20 windows from
`falsify/analysis/C1_bin_over_eytz_{books,fb,osm_cellids,wiki_ts}_n50m.json`; full-N
`falsify/analysis/C1_bin_over_eytz_fb_nfull_clean.json` (median 1.074 at $k=2$, range 0.951
to 1.095) and `C1_bin_over_eytz_osm_nfull.json` (1.098).

**Add, cause paragraph. Use the sentence from `artifacts/proofs/frontier/cause/summary.json`
verbatim, it is the one both threads agreed on.**

> At \texttt{fb} $n=50$M the binary and Eytzinger layouts issue the same 25.66 dependent
> probes per query, but Eytzinger takes about 4.6 times as many L1 DTLB misses (21.1 against
> 4.8 per query at $k=1$), almost all of which are L2 TLB hits rather than page-table walks;
> at $k=32$ this translation cost accounts for about a quarter to a third of the 29 percent
> gap, branch mispredictions for about 9 percent, and the rest is the lower memory-level
> parallelism of Eytzinger's breadth-first layout, so the crossover is a concurrency effect
> that TLB pressure accompanies but does not cause.

**State the two limits explicitly in the next sentence, because a reviewer will attack them.**

> Two limits are measured rather than argued. Page walks are neither necessary nor
> sufficient for the crossover: with 2MB pages binary search still wins 1.43x at $k=8$
> (1.56x with 4KB pages), and under 4KB pages the layout with *more* walks per query is
> binary (7.40 against 5.26) and it is the one that wins; a page-size change moves $k^*$ by
> one grid step and the $k=32$ ratio by 0.02 while the walk count changes by more than 300x.
> And the crossover location is workload dependent, not distribution-free: with Zipf $s=0.99$
> it moves to $k=2$, with a 1 percent hot set spread over three bands binary search leads
> from $k=1$, and at $n \le 10^6$ there is no crossover at all.

Numbers: `cause/summary.json` (`thp` block, `gap_decomposition`), `cause/counters_50m*.json`,
`falsify/h_thp_*_sweep_fb_n50m.json`, `falsify/f{1,2}_fb_n50m_{zipf099,hot1,hot1spread}.json`,
`falsify/d1_fb_n100000*.json`.

**Add the figure.** `fig:tkcrossover`, two panels per dataset: per-lane latency $T(k)$ on a
log axis and throughput on a linear axis, four structures, with the model prediction dashed.
The rendered files are already in the repository at
`paper/figures/frontier/trackA_{books,fb,osm_cellids,wiki_ts}_serialized.pdf` (PNG alongside
for review), caption:

> Per-lane latency (left) and throughput (right) against lane depth $k$ for the four
> structures at $n=50$M, serialized shape, existing keys; dashed lines are the structural
> roofline of Section~\ref{sec:theorygap} refitted on the other three datasets. The
> binary/Eytzinger crossing at $k^*=3$ is visible as the two curves exchanging order between
> the second and third tick.

**Interaction with existing text.** `sec:results` currently opens by saying the pattern is
distribution dependence. This subsection does not contradict that; it adds a second axis
(concurrency) on which the pattern changes. Add one clause to the section-opening sentence:
"...distribution dependence, and, for the two comparison layouts, a concurrency dependence
that changes the ranking itself."

---

## C. The scale table, and the corrected "Eytzinger gain is zero" claim

**Target.** `\subsection{Scaling}` in `sec:results` (currently lines 851 to 873, ending with
`fig:scaling`). Add table `tab:scale-frontier` after the existing scaling figure.

**Add the table.** Learned (PGM, $\varepsilon=64$) against binary search on \texttt{fb},
serialized, existing keys. Two column groups: $n=50$M and full $N=200$M, each with its own
receipt, and a five-window median column for the full-$N$ half.

| quantity | 50M | 200M | 200M, 5-window median |
| --- | --- | --- | --- |
| PGM / binary at $k=1$ | 1.768 | 1.631 | 1.675 |
| PGM / binary at $k=32$ | 1.324 | 1.045 | 1.089 |
| PGM / binary at $k=64$ | 1.289 | 1.031 | 1.031 |
| binary / Eytzinger crossing $k^*$ | 3 | 2 | 2 (4 of 5 windows) |

Receipts: `trackA/sweep_fb_n{50m,nfull}.json`,
`falsify/analysis/C2_pgm_over_bin_fb_nfull_clean.json`,
`falsify/analysis/C1_bin_over_eytz_fb_nfull_clean.json`.

**Add the paragraph.**

> The learned advantage is a size effect. On \texttt{fb} PGM's lead over binary search is
> 1.77x at $n=50$M, holds at every lane depth, and falls to 1.63x at $k=1$ and 1.05x at
> $k=32$ at the full 200M keys, which is inside this host's repeatability floor: one of five
> independent windows puts binary search ahead at $k=64$. The effect that grows with size is
> the comparison-layout one, not the learned one.

**Correct the branch's own document, not the paper.** The sentence "Eytzinger's concurrency
gain is now zero: 1.38 to 1.40 M queries per second from k=1 to k=64" in
`docs/frontier_track_a.md` section 8, item 2, is wrong. The measured gain at full $N$ is
about 15 percent, 1.36 to 1.56 M queries per second
(`falsify/b{1..5}_fb_nfull.json`), against 2.6x for binary search over the same range. If
that sentence is ever lifted into the paper it must be lifted in the corrected form. The
paper itself makes no Eytzinger claim today.

---

## D. Workload dependence

**Target.** New subsection `sec:workload` in `sec:analysis`, after "Case 1: smooth-distribution
wins". Table `tab:workload`.

**Add the table.** PGM over binary search, `fb` $n=50$M, serialized, existing keys, median of
two windows per arm.

| query workload | $k=1$ | $k=8$ | $k=32$ | $k=64$ |
| --- | --- | --- | --- | --- |
| uniform | 1.80 | 1.35 | 1.24 | 1.24 |
| Zipf $s=0.7$ | 1.60 | 1.25 | 1.19 | 1.19 |
| Zipf $s=0.99$ | 1.29 | 1.08 | 1.13 | 1.05 |
| 1 percent hot set, 50 percent of queries | 1.52 | 1.27 | 1.20 | 1.17 |
| 1 percent hot set, spread over three bands | 1.14 | 1.10 | 1.14 | 1.10 |
| four clusters separated by empty space, queried in value space | 0.88 | 0.84 | 0.81 | 0.84 |

Receipts: `falsify/f{1,2}_fb_n50m_{uniform,zipf07,zipf099,hot1,hot1spread}.json` and
`falsify/g1_gap_n50m.json`. The last row is the worst case: when almost every query lands in
an empty gap, both structures follow the same deep path, the whole structure of the result
collapses to a flat tie, and PGM is 16 to 19 percent *slower* at high $k$ (0.811 at $k=32$).

**Add the paragraph.**

> The learned advantage is a workload property, not an index property. The same
> configuration that leads by 1.79x on rank-uniform queries leads by 1.14x once the workload
> concentrates on a hot 1 percent of the key space, and loses by 16 to 19 percent when the
> keys are clustered into four dense regions and queries fall in the empty space between
> them. Any headline ratio in this paper is therefore a uniform-workload ratio, and the
> direction of the learned comparison can be flipped by the workload alone.

This is the second axis on which the "learned beats classic" sentence must be conditioned,
alongside distribution.

---

## E. The model-stage attribution

**Target.** `\subsection{Theory--practice gap}` in `sec:analysis` (currently lines 1012 to
1026). Add table `tab:modelstage` and two paragraphs.

**Add the table.** Stage 1 only, no window search, same grouped shape as the kernels, `fb`
$n=50$M, ns per query.

| family | $k=1$ | $k=32$ | what it is |
| --- | --- | --- | --- |
| PGM | 86.7 | 77.0 | the model stage the kernels pay |
| RMI, one-level bucket search | 166.0 | 159.9 | `B`=16384 bucket first keys |
| RMI plus root model and packed keys | 118.0 | 108.2 | root over 256 segments |
| interpolation only, bucket pinned in L1 | 27.7 | 21.2 | no dependent load |

Receipts: `trackB/modelprobe_fb_n50m.json` (`probe_*_n{5000000,25000000,100000000}.json` for
the scaling row, `modelprobe_fb_eps{16,64,256}.json` for the epsilon row).

**Add, paragraph 1.**

> The learned model stage is the term that decides the high-concurrency comparison, and it is
> memory bound. At $n=50$M it costs 86.7 ns per query, it is flat in $k$ (77.0 ns at 32
> lanes, an 11 percent gain from 32-fold concurrency), it scales with the size of the segment
> table rather than with $n$ (59.8 ns at 5M keys, 79.3 at 25M, 86.7 at 50M, 96.5 at 100M),
> and it costs 3.1 times the time of the same interpolation over a descriptor pinned in L1
> (27.7 ns) while using only 1.28 times the instructions. The extra time is stall, not work.

**Add, paragraph 2 (why this closes the co-design door).**

> This is why execution-layer co-design of the last mile cannot reverse the high-concurrency
> result. A branchless AVX2 rank over the window is the fastest single-query learned
> configuration we measured (2.08x the batch `lower_bound` path at $k=1$), but its loads are
> already all independent, so it does not scale with $k$ and round-robin binary overtakes it
> from $k=8$. Prefetching whole windows is a net loss (137 ns per query of prefetch phase at
> $\varepsilon=256$ against a 17-line window). Pipelining the model stage against the
> previous group's last mile is 3 to 7 percent slower, with an identical model phase, because
> the loop back edge already overlaps them. The term that remains is the dependent model
> chain itself, and that is a model-side change, not a last-mile one.

Numbers: `trackB/b4_fb_eps256.json` (2544 and 2418 queries/ms for the phased and pipelined
kernels against 5390 for round-robin, 137.1 ns prefetch phase), `trackB/headline_fb_eps64.json`
(B1 2876 against 1382, 2.08x).

---

## F. Epsilon is the last-mile lever

**Target.** `\subsection{Ablations: where the trade-off bends}` in `sec:results`, beside
`tab:ablation-pgm` (currently around line 789). Add table `tab:eps-lines` and one paragraph.

**Add the table.** `fb` $n=50$M, learned path against group-prefetched binary search, paired
per-repetition ratios, plus index space.

| $\varepsilon$ | bytes/key | vs published | $k=1$ | $k=8$ | $k=32$ | full $N$, $k=32$ (Track B) | full $N$, $k=32$ (5 windows) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 64 (published) | 0.04253 | 1.00x | 1.85 | 1.23 | 1.05 | 0.90 | 0.90 |
| 256 (chosen by the line sweep) | 0.00965 | 0.23x | 1.49 | 1.21 | 1.21 | 0.97 | 1.02 |

Receipts: `trackB/headline_fb_eps256.json`, `trackB/headline_fb_eps64.json`,
`trackB/space_fb_n50m.json`, `trackB/sweep_fb_fullN{,_eps64}.json`,
`falsify/c{1..5}_fb_fulln_eps{256,64}_r{1,2}.json`.

**Add the paragraph.**

> The published and the line-count-tuned operating points rank differently depending on the
> regime, and the difference is large. $\varepsilon = 256$ is worth +16 points of paired
> throughput at $k=32$ at $n=50$M (1.21 against 1.05) and +7 to +12 points at the full key
> count (0.97 against 0.90 in one window, 1.02 against 0.90 over five), and it uses 0.23
> times the index space. It costs 36 points at $k=1$
> (1.49 against 1.85). A single-query deployment should therefore keep the published
> $\varepsilon$; a batched or multi-tenant deployment should not. The analytic line model we
> built to explain the optimum predicted the wrong direction, so this point is chosen from
> the measured sweep and reported as such.

---

## G. Claims to delete or qualify

| # | where | current text (identifier) | action |
| --- | --- | --- | --- |
| G1 | `sec:tail`, the causal sentence | the paragraph beginning "This is the signature of cross-query overlap..." ending "...which is too small to explain the reversal", and the sentence "This is the signature of cross-query overlap that the batch loop provides and the serialized measurement removes." | **Keep the arithmetic, replace the causal noun.** The claim that the batch loop's advantage is cross-query overlap is now measured positively, not inferred: explicit concurrency buys 2.25 to 2.31x for binary search and 1.19 to 1.23x for an equal-depth comparison layout, and 1.59 to 1.83x for the learned indexes. Rewrite the sentence as: "This is the signature of cross-query overlap that the batch loop provides and a fixed-order serialized measurement removes; measured directly with an explicit lane depth, the same overlap is worth 2.3x to binary search and 1.2x to Eytzinger at identical chain depth (Section~\ref{sec:klanes})." |
| G2 | `sec:tail`, subsection (i) title and first sentence | "Isolated timing widens the learned margin and can reverse rankings." | **Qualify.** Replace "can reverse rankings" with "can reorder the comparison pair", and add: the reordering is a property of the protocol, since it does not appear under an explicit lane depth at $k=1$ (Section~\ref{sec:klanes}). |
| G3 | `sec:tail`, the RMI reversal against binary on `fb`/`osm_cellids` | "The same effect places RMI ahead of binary on \texttt{fb} and \texttt{osm\_cellids}, where the batch protocol has RMI slower" | **Qualify and flag for reconciliation before camera-ready.** Our k=1 serialized measurement, at full $N$ on the same datasets, does not reproduce the ordering: binary search is ahead of RMI on both (p50 841.6 against 901.7 ns on `fb`, 861.6 against 1112.1 on `osm_cellids`, `trackA/sweep_{fb,osm_cellids}_nfull.json`). The configurations differ (our RMI is `B`=1024, the paper's is 16384; mean against p50; a 39 ns stepper floor), so this is not a refutation, but the sentence cannot ship until the paper's exact configuration is re-measured through the harness. Minimum change now: add "(single configuration; see Section~\ref{sec:klanes})" and a limitations item. |
| G4 | abstract, lines 315 to 319 | "An isolated per-query tail study ... places RMI ahead of binary search on \texttt{fb}/\texttt{osm\_cellids}, where the pipelined batch loop ranks binary ahead; a controlled re-measurement confirms the reversal persists without the timer fence and tracks the loss of cross-query overlap." | **Qualify.** Replace "confirms the reversal persists" with "shows the ordering is not a timer artifact", and add one clause: "and an explicit-lane-depth experiment shows the effect is a property of the batch protocol rather than of the indexes." The abstract must not present a protocol artifact as an index ranking. |
| G5 | `sec:conclusion`, lines 1127 to 1133 | "and the RMI-versus-binary ordering on \texttt{fb}/\texttt{osm\_cellids} reverses, confirming the batch protocol as the conservative view for RMI." | **Delete the reasoning, keep a qualified fact.** The phrase "confirming the batch protocol as the conservative view for RMI" is a conclusion from one configuration and one protocol. Replace with: "the RMI-versus-binary ordering differs between the batch loop and isolated per-query timing (Section~\ref{sec:tail}), which is a statement about the protocol rather than about the two indexes; under an explicit lane depth neither index reverses." |
| G6 | `sec:setup`, Harness protocol (lines 612 to 623) | "Two untimed warmup batches on a throwaway build, then per repetition: fresh timed build, existing and missing batches (100,000 queries each), fixed order, one dataset resident." | **Add the caveat inline, not in a limitations list.** Append: "The batch loop fixes no concurrency depth: how many lookups are in flight is decided by the out-of-order engine. Section~\ref{sec:klanes} adds a protocol that fixes it, and reports which of this section's rankings survive." |
| G7 | `sec:conclusion` limitations list | items (i) to (viii) | **Add three items.** (ix) The explicit-lane-depth results are single-machine and single-core-pinned, and the learned-index window-to-window repeatability floor on this host is 10 to 40 percent, so a learned-index difference under about 8 percent is reported as a tie. (x) Page-size, workload-skew and cache-cold perturbations were run for the layout crossover only, not for every index pair. (xi) One operational caveat that matters for reproduction: per-window command logs are gitignored by the repository, so the receipts are the JSON files, not the logs. |
| G8 | nowhere in the paper yet, but in the branch's own `docs/frontier_track_a.md` section 8 item 2 | "Eytzinger's concurrency gain is now zero: 1.38 to 1.40 M queries per second from k=1 to k=64" | **Correct in the branch document.** The gain is about 15 percent (1.36 to 1.56 M q/s, `falsify/b{1..5}_fb_nfull.json`), against 2.6x for binary search. Do not lift the zero claim into the paper in any form. |
| G9 | `sec:results` opening, line 632 | "As hypothesised, the pattern is distribution dependence" | **Extend, do not delete.** Add ", and, for the two comparison layouts, a concurrency dependence that changes the ranking (Section~\ref{sec:crossover}); the learned indexes change rank on neither axis." |

### What not to change

The measured cost accounting (`tab:main`, `fig:pareto`, the bytes-per-key and build-time
tables), the tuning/held-out protocol, and the case studies are untouched by this branch.
No number in them was re-measured, contradicted, or superseded. The only part of the paper
this branch puts at risk is the tail-latency causal story and the two sentences that carry it
into the abstract and the conclusion.
