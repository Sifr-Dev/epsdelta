# Cascade memo: what is worth extracting into a standalone Sifr-Dev project

Three candidates, in priority order. Each is judged on a single question: would someone who
never read this paper want it, and would they pay for it? Rough sizes are source lines in
this repository today, which is an upper bound on the extraction, since all three would lose
the epsdelta-specific adapters.

The mission's own verdict bounds this memo. The branch produced no headline win, so no
candidate should be pitched as "the faster learned index". What it produced is a measurement
instrument, a component, and a predictive model. In descending order of transferability:

---

## i. The k-lane MLP lookup harness (strongest candidate)

**What it is.** A measurement instrument that fixes memory-level parallelism explicitly
instead of leaving it to the out-of-order engine: k independent search state machines advance
round-robin, one dependent probe per lane per round, with four execution shapes (batch,
serialized, pipelined, two-stage), an inline oracle gate that compares every timed query
against `std::lower_bound` before any timing counts, a quiet-host gate that refuses to time
when the machine is busy, and a versioned JSON receipt that records git SHA, branch, ISO
time, load average before and after, governor and EPP, per-CPU frequency, TSC calibration,
nproc, dataset and n, oracle checked and mismatched counts, and per-group medians with IQR.

**Size.** About 3.2k lines of C++ for the harness itself
(`src/frontier_benchmark.cpp` 2005, `include/frontier/stepper.hpp` 412,
`host_probe.hpp` 333, `eytzinger.hpp` 93, `stats.hpp` 89, self-test 194) plus a 60-line window
wrapper and one page of documentation. A standalone extraction would be nearer 2k lines plus
a small driver interface, because the four index adapters become plugins.

**The case.** This is the only artifact in the branch that is not about learned indexes. The
k-lane protocol answers a question that every microarchitecture paper about pointer-chasing
structures has to answer badly today: what does this structure do when you control the number
of outstanding misses rather than hoping the compiler and the window cooperate? The branch's
central negative result is exactly a measurement result, that the learned reversal is an
artifact of the loop shape, and it could only be established because the harness made the
loop shape a parameter. The three disciplines that make it credible are also the parts that
transfer: the oracle gate (no timing without a correctness pass), the quiet-host gate with
its self-thread correction, and the receipt schema that makes a number falsifiable without
the author. Anyone measuring a new index, a new cache-line layout, or a new prefetch strategy
would use it unchanged, and the falsification thread proved it can be re-pointed: its skew
driver re-implemented only the query draw and reproduced the harness to within 2 to 9 percent.

**What must be true for it to be worth a standalone project.** (1) A consumer exists that is
not this paper: at least one person measuring a structure with a dependent-load chain who is
not a co-author, and at least one second machine, because a measurement instrument validated
on one host is a host configuration file. (2) The driver interface can be decoupled from these
four indexes, since the interface today is a small set of accessors on the wrappers; the
release is a header-only span of concepts plus one binary. (3) The privileged parts must be
optional: the governor and EPP flip needs `sudo`, so the tool has to be useful, and honest
about its own noise floor, without it. (4) The receipt schema needs a version and a
validator, so an old receipt stays readable when the fields grow. If those four hold, the
release proposition is "a reproducibility harness for dependent-load index structures,
including the gate and the failure modes, in one binary". If only the first fails, the honest
fallback is to keep it as the paper's artifact appendix, which is where it is now.

---

## ii. The line-aware epsilon selector with an AVX2 branchless last mile (a component)

**What it is.** Two small header-only pieces. `simd_window.hpp` computes a rank inside a
sorted window of at most `2*eps+1` keys with four `_mm256_cmpgt_epi64` comparisons at a time,
no branches, an early exit on the first 4-key block that is not entirely below the key, and an
exactness argument that reduces to counting window elements below the key. `epsilon_lines.hpp`
prices a candidate epsilon by its expected cache-line traffic, window lines growing with
epsilon against model lines growing with the segment count, and picks the interior minimum.

**Size.** About 365 lines for the two headers, 407 for the exhaustive self-test that checks
window widths 0 to 64 at every offset of dense, strided, all-equal, duplicate-run, clustered
and single-key arrays. A standalone project is a header pair plus a CMake package plus the
self-test: under 1k lines, no dependencies.

**The case.** The measured value is real but bounded. The branchless last mile is the fastest
single-query learned configuration measured, 2.08x the batch `lower_bound` path at k=1 and
1.23x the wrapper's own `lower_bound` inside the same window, at 2876 queries/ms against 1382
for the batch `std::lower_bound` path. The epsilon selector is worth +16 points of paired
throughput at k=32 at 0.23x the index space, which is a rare combination: faster and an order
of magnitude smaller. Both are small enough to be a dependency rather than a framework, and
both are exact, so they are safe to drop into a production lookup path.

**Its honest limits, which the pitch has to carry.** It helps at k=1 and through mid-k and is
overtaken at k>=8 by a group-prefetched round-robin binary search inside the same window; it
does not scale with k because its loads are already independent, so it has nothing left to
exploit. It also does not touch the model stage, which is the dominant term (86.7 ns against
a window cost in the tens of nanoseconds). The selector's own analytic model predicted the
wrong direction, and the chosen point comes from the measured sweep, so the header ships a
measurement recipe rather than a closed form. That makes it a component and not a winner: the
right release is "drop this into your last mile, and re-run our sweep to pick epsilon for your
key set", not "use our epsilon".

**What must be true for it to be worth a standalone project.** (1) A workload exists where the
single-query or low-k regime dominates, for instance an in-memory point-lookup service rather
than an analytics scan; if every deployment is batched, the component loses where it matters.
(2) The +16 point epsilon gain replicates on a second dataset and a second epsilon family
(the sweep covered PGM and RMI, both at 50M keys on one host). (3) Portability is settled
before release: the kernel is AVX2-specific, and the fallback for other ISAs must be a
different algorithm, not a slower intrinsic. If (1) fails this stays an appendix; if (2) holds
but (1) does not, the epsilon selector alone is still a small, publishable method note.

---

## iii. The structural roofline model as a prediction tool

**What it is.** A closed form for per-lane lookup latency against lane depth,
`T(k) = floor(k) + ||(T_lat, k*S)||_q`, where every input except three global constants is
measured on the structure: chain depth, DRAM fills per query, DTLB misses per query,
instructions per query, and the k=1 per-lane latency. `S` combines the memory-transaction
service time with the compute service time, and the quadrature exponent `q` smooths the
transition between the latency-bound and service-bound regimes.

**Size.** About 600 to 700 lines of Python, mostly the fitting and evaluation harness around a
twenty-line formula, plus the plotting. A standalone project would be that formula, a
measured-input collector, and a validation suite: small in code, large in evidence.

**The case.** It is the most intellectually novel thing in the branch, and it is the part a
reviewer is most likely to remember, because it predicts rather than ranks. Accuracy out of
sample, with the three constants refitted per holdout and frozen before evaluation: 11.5
percent mean absolute relative error on `books`, 8.4 on `fb`, 9.8 on `osm_cellids`, 11.2 on
`wiki_ts`, against a pre-registered 15 percent bar. It picks the binary-versus-Eytzinger
winner 43 of 44 times at k>=2 where the trivial "k=1 winner stays winner" rule manages 4 of
44, orders pairs 95.8 percent of the time against 76.0 percent, locates the crossover within
one grid step on all four datasets, and transfers to four distributions it never saw with 8.0
percent mean error. Two pre-registered simpler forms failed (16 to 27.9 percent), which makes
the structural version a result rather than a curve fit.

**Its failure mode, which is also the interesting part.** It mis-prices RMI on `osm_cellids`
by about 30 percent, because it prices dependent window probes by instruction count and
assumes they are L1-resident, while on that dataset they are L2 misses that other lanes cannot
overlap; that single error produces nine of the eleven ordering misses on that holdout. And it
gets pairs that are inside the host noise wrong, as it should: on synthetic data binary against
RMI is decided by a 2 percent gap (293 against 295 ns of service time) and the model signs it
the wrong way 43.8 percent of the time. The exponent `q` was chosen on a real-data holdout, so
that choice is not out of sample, and any write-up has to say so.

**What must be true for it to be worth a standalone project.** (1) It has to predict a
structure it has never seen, not just the fourth dataset of the same benchmark; the synthetic
transfer is encouraging but the inputs (DRAM fills, DTLB misses) are still harvested by the
same instrument on the same host. (2) The measured-input step has to be cheap, or the tool is
a nice theory with an expensive prerequisite; today it needs counters that a laptop allows
only at `perf_event_paranoid` 1, and some of them are unavailable on this kernel. (3) The RMI
failure mode has to be fixed by adding a dependent-hit-chain term, since a model that is
systematically 30 percent off on one of the four structures will not be trusted to choose
between them. (4) It needs a second machine to show the three constants are properties of the
core rather than of this laptop. Conditions (2) and (4) are the expensive ones.

---

## Verdict

Extract (i). It is the only candidate whose value does not depend on the branch's headline
result, it is the only one a person outside learned indexes would adopt, and the branch's
strongest claim (that the learned reversal is a protocol artifact) is exactly the kind of
claim only an instrument can make. (ii) is a good component and a weak project: it is worth
releasing as a header pair bundled with (i) rather than as its own repository. (iii) is the
best science and the weakest product: fund it as a follow-up experiment with a model-side
change attached (a cache-resident model whose dependent path is short, the one lever the
attribution leaves open), and it either becomes the paper that this branch could not write,
or it stays a good negative with a very precise error model.
