# QA Defense — Anticipated Instructor Questions

Team Epsilon Delta — *Introduction to Algorithms — Experimental Algorithmics Project*
(Faculty of Artificial Intelligence, Kafrelsheikh University; Instructor: Dr. Fatma M. Talaat)
Topic 2: Learned indexes vs. classic search

**Research question (verbatim):** "Do learned indexes (RMI, PGM-index) beat binary search and B+-trees on real key distributions, and what does each cost in memory and build time?"

## How to use this file

Each entry gives: (1) the short defensible answer to give live, (2) the supporting
argument, and (3) the exact evidence pointer, with measured values filled in
from the clean benchmark run (results/summary.csv). Never improvise a latency,
memory, build-time, or p-value in the defense; name its proof artifact
(see `PROOFS.md`). Headlines: PGM eps=64 beats binary search on all 4 datasets
(1.20-1.82x, p<=0.047); RMI wins only books/wiki_ts (existing queries); TLX slowest everywhere.

## Evidence map (question → artifact to cite)

| # | Question | Cite (figure / proof file / CSV) |
|---|---|---|
| 1 | Why correctness first? | `artifacts/proofs/correctness_test.log`; oracle design in proposal H3 |
| 2 | Tuning leakage? | Config + split seed in run log (`artifacts/proofs/reproduce_run.log`); ablation figures in `paper/figures/ablation_pgm.pdf`, `ablation_rmi.pdf` |
| 3 | Wilcoxon pairing? | `artifacts/proofs/wilcoxon_stats.csv` |
| 4 | Cache warmup / timer noise? | Harness config in `artifacts/proofs/reproduce_run.log`; `artifacts/proofs/machine_info.txt` |
| 5 | Memory accounting (B-tree / PGM / RMI)? | `paper/figures/pareto.pdf`; `results/summary.csv` memory columns |
| 6 | Why does osm (`osm_cellids`) fail / not help? | `artifacts/proofs/case_studies.json`; `paper/figures/latency_by_dataset.pdf` |
| 7 | Break-even point? | `paper/figures/pareto.pdf`, `ablation_pgm.pdf`, `ablation_rmi.pdf`; `artifacts/proofs/scaling_fits.json` |
| 8 | Threats to validity? | `artifacts/proofs/sanity_check.md`; limitations in paper/slides |
| 9 | Reproducibility? | `artifacts/proofs/reproduce_run.log`; `./scripts/reproduce.sh`; `PROOFS.md` index |

---

## 1. Why correctness first?

**Short answer:** A fast wrong answer is worthless. Every method must return exactly
the oracle's `lower_bound` position before its speed means anything.

**Argument:** Learned indexes predict a position; prediction can be wrong by
design. We therefore (a) search a bounded window around the prediction and fall
back to binary search, so correctness does not depend on model quality (proposal
H3), and (b) verify with an independent oracle (`std::lower_bound`, spot-checked
by brute force) over tuning + held-out queries, absent keys, and edge cases. Any
disagreement disqualifies that configuration from timing until fixed and retested.
This also protects the comparison itself: without the gate, a buggy "fast" learned
index could silently return wrong positions and appear to win.

**Cite:** `artifacts/proofs/correctness_test.log` — 100% PASS: 35,067,327 synthetic + 28,000,576 real SOSD queries, 0 failures (books/fb/osm n=200,000,000; wiki_ts deduped 90,437,011); proposal H3.

## 2. How do you avoid tuning leakage?

**Short answer:** Hyperparameters are chosen on a disjoint tuning query set; all
reported numbers use held-out queries that were never used for tuning or fitting.

**Argument:** Queries are split deterministically (seed recorded in configuration)
into tuning vs. held-out, disjoint sets. RMI bucket count, PGM ε, and B+-tree
fanout are selected on tuning queries only. Learned models are fit to the
keys/positions — that is the CDF-learning task itself — but held-out queries never
fit models and never choose hyperparameters. If anything is ever retuned after
seeing held-out results, we will disclose it and label it exploratory rather than
confirmatory.

**Cite:** `scripts/run_benchmarks.sh` (tuning seed 777 on 10M prefixes; held-out seed 42 on full data; log in `artifacts/proofs/reproduce_run.log`); figures `paper/figures/ablation_pgm.pdf`, `paper/figures/ablation_rmi.pdf`.

## 3. Why Wilcoxon, and why paired?

**Short answer:** The same held-out queries are run on every method, so latencies
are naturally paired per query; Wilcoxon's signed-rank test compares them without
assuming latency is normally distributed.

**Argument:** Pairing removes per-query difficulty variance (some queries are
inherently slower) that would swamp an unpaired test. Latency distributions are
skewed and heteroscedastic, so a rank-based non-parametric test is safer than a
t-test on raw ns/query. We report the median paired difference (effect size)
alongside any p-value, apply the pre-specified multiplicity handling across the
family of comparisons, and will call a statistically significant but practically
tiny effect tiny. Headline latencies are median + IQR over 7 repetitions, never
means alone.

**Cite:** `artifacts/proofs/wilcoxon_stats.csv` — e.g. PGM vs binary: W=0, p=0.0156, speedup 1.82x (books), 1.32x (fb), 1.40x (osm), 1.20x (wiki_ts, W=2, p=0.0469), n_pairs=7. Counter-examples to cite honestly: wiki_ts RMI missing-query comparison is NOT significant (W=6, p=0.219) and wiki_ts PGM missing is n.s. (p=0.109) — no star in the main table.. Analysis owner: Yousef.

## 4. How do you handle cache warmup and timer noise?

**Short answer:** Untimed warmup before each timed batch, 7 repetitions with
median/IQR reporting, interleaved/rotated method ordering where feasible, and the
full environment recorded.

**Argument:** Cold caches and branch predictors would otherwise dominate the
first measurements and penalise whichever method ran first. Warmup puts the
working set in steady state — which is also the regime our ns/query claims refer
to; cold-cache behaviour, if mentioned, is a separate labelled experiment. Median
+ IQR over 7 reps resists outliers from timer interrupts and scheduling noise,
and retaining rep-level spread prevents false precision. One dataset is loaded at
a time so RAM pressure does not contaminate timing.

**Cite:** `results/benchmark_run.log` + `scripts/run_benchmarks.sh` (warmup 2, 7 reps, fresh build per rep); `artifacts/proofs/machine_info.txt` (Ryzen 7 7435HS, 15 GiB, g++ 16.2.1, -O3 -DNDEBUG). Note run 1 interference: parallel compiles made osm binary reps bimodal (823-2612 vs clean 430-445 ns/q); preserved in `artifacts/proofs/run1_interfered/`, superseded by clean run — rankings unchanged.

## 5. How is memory accounted for — B+-tree vs. PGM vs. RMI?

**Short answer:** Two numbers, always labelled: index-only bytes (structure
excluding the shared sorted key array) and total bytes (including the key array),
each also expressed as bytes/key.

**Argument:** The accounting asymmetry is the trap: binary search shares the key
array and adds nothing; a B+-tree reorganises keys into nodes (internal nodes,
separators, fill-factor slack are index cost); RMI stores model parameters per
second-stage model; PGM stores its segments. Counting only models for learned
indexes but whole trees for the B+-tree — or silently including/excluding the key
array — would rig the comparison. Sizes are computed from the structures
themselves, with peak RSS recorded only as a cross-check. The RQ's "what does each
cost in memory" is answered with both definitions so the reader can apply either.

**Cite:** `paper/figures/pareto.pdf`; `results/summary.csv`: index-only at 200M — binary 24 B, PGM eps=64 0.19-8.51 MB, RMI B=16384 1.31 MB, TLX (key,rank) btree_map index-only 10.5625 B/key (955 MB @90.4M keys / 2,112 MB @200M; total 18.5625 B/key). PGM size = upstream `size_in_bytes()`; RMI = 16384 x 80 B/bucket; TLX total = node-layout estimate from `get_stats()` (leaf 280 B / inner 272 B per node at slotmax 16), data_bytes = n_unique x 8 B key payload, so ranks + node overhead sit in index-only (documented in the wrapper header).

## 6. Why would osm (`osm_cellids`) fail — i.e., why might learned indexes not help there?

**Short answer:** Learned indexes only help when the CDF is approximable by the
model class; distribution shape is exactly the variable H1 tests, and `osm_cellids`
is our hard case — measured verdict: RMI loses to binary search (565.6 vs 436.7 ns/q), PGM still wins (314.8 ns/q).

**Argument:** RMI's linear second-stage models and PGM's piecewise-linear segments
predict well only where the CDF is locally near-linear. Where local linearity
fails, prediction error — hence the window that must still be searched — grows,
and the model overhead (extra memory touches, segment/model lookup) can erase or
reverse any gain over binary search. That is a *result*, not an embarrassment:
RQ asks where learned indexes beat classics, and a per-dataset failure case with
a fit-based explanation (error-window size vs. covered range) is evidence for H1.
We must not assert the explanation before measuring the error windows; the case
study will report them.

**Cite:** `artifacts/proofs/case_studies.json` — osm RMI worst bucket 0 (segment 0..12207): max_abs_error 90,940 keys (vs 3,359 books, 6,100 fb, 2,935 wiki); clustered/gapped cell-id CDF breaks per-bucket linear fits. PGM's epsilon guarantee caps error at 64 by construction. Figure: `paper/figures/latency_by_dataset.pdf`.

## 7. Where is the break-even point?

**Short answer:** Break-even is reported as regions on trade-off curves — latency
vs. index-only memory and build time — not as a single magic ε or bucket count.
Measured break-even vs binary search (existing queries, full N): PGM 2,226,512 (books) / 4,033,407 (wiki) / 5,911,449 (fb) / 4,664,403 (osm) queries; RMI 18,941,037 (wiki) / 51,664,402 (books), never on fb/osm (slower per query).

**Argument:** For PGM, decreasing ε narrows the search window but adds segments
(memory + build). For RMI, more second-stage models sharpen predictions but add
parameters. Break-even against binary search/B+-tree therefore depends on: the
dataset's CDF fit, whether the key array and model fit comfortably in cache, and
how much build time and memory the application can amortise over query volume.
We will identify, per dataset, the configuration region where held-out median
latency first beats both baselines and what that region costs in bytes/key and
build ms; if no region beats the baselines on a dataset, that is the answer for
that dataset (see Q6).

**Cite:** `paper/figures/pareto.pdf`, `ablation_pgm.pdf`, `ablation_rmi.pdf`; `artifacts/proofs/case_studies.json` (break_even_table) and `scaling_fits.json` (log-log slopes ~0.13-0.25, all sub-linear in N as cache effects dominate over log steps).

## 8. What are the main threats to validity?

**Short answer:** Single-machine absolute timings, static indexes on these four
SOSD distributions only, steady-state (warmed) cache regime, and tuning-split
variance — each stated, none hidden.

**Argument:**
- *Internal:* harness artefacts (query order, timer resolution, thermal state)
  could bias comparisons — mitigated by warmup, interleaving, 7 reps, median/IQR,
  and the qualitative sanity check against published SOSD/PGM trends before any
  number is trusted. Sanity-check direction mismatches trigger investigation, not
  publication.
- *Construct:* ns/query in steady state is not end-to-end system latency; we claim
  the former only.
- *External:* results transfer to other hardware, distributions, or dynamic
  (updating) workloads only with re-measurement; inserts/updates are out of scope
  for this static study.
- *Statistical conclusion:* multiplicity across many comparisons — handled by the
  pre-specified correction and effect-size-first reporting (Q3).

**Cite:** `artifacts/proofs/sanity_check.md` (complete: PGM-win/RMI-build-order trends corroborated; B-tree-vs-binary direction contradicts SOSD'21, traced to TLX node layout/pointer chasing after the (key,rank) rank-translation fix); paper Limitations; `machine_info.txt`.

## 9. How is this reproducible?

**Short answer:** One command (`./scripts/reproduce.sh`) rebuilds and reruns the
pipeline; every reported number traces to a file in `artifacts/proofs/` indexed
by `PROOFS.md`.

**Argument:** Dependencies are pinned (versions/ commits recorded in the README
dependency table — to be filled with SHAs after the C++ integration lands), build
flags and the machine description are captured per run (`machine_info.txt`), dataset provenance
(checksums/counts in `sosd_provenance.md`, split seeds 777/42 in the driver), pinned deps PGM c6fcf3d / TLX v0.6.1 b6af589, and the run log is
itself a proof artifact (`reproduce_run.log`). A reader who reruns the script on the recorded
configuration should reproduce the *trends and conclusions*; exact ns/query will
vary with hardware, which is why `machine_info.txt` is part of the evidence, not
an afterthought.

**Cite:** `artifacts/proofs/reproduce_run.log`; `PROOFS.md` master index;
`artifacts/proofs/citations_audit.md` (12 publications verified against publisher/arXiv/DBLP pages).

---

## If asked for a number not in the artifacts

Say so plainly, name the artifact that would contain it, and explain what decision
it will inform. Example: "Median held-out latency for PGM-index on `fb` is 320.0 ns/query
in `results/summary.csv` (group fb_200M_uint64, n=200000000, eps=64, existing)." Every
headline number in this sheet was read from those files; inventing a plausible-looking
number is the one unforgivable answer in this defense.
