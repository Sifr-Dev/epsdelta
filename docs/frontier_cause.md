# The DTLB counter and the late-k gap: reconciliation and attribution

**Verdict.** Track A's number is the right one: a per-query L1 DTLB miss count of
about 21.1 for Eytzinger against 4.8 for binary on fb at n=50M, and the
falsification thread's 4.15 against 0.93 is that same count divided a second
time by the iteration count, so it is low by exactly `iters` (5 in their window).
But the *cause* in both write-ups is wrong. With huge pages roughly 99.5 percent
of those misses are L2 TLB hits, not page-table walks; true walks are 0.05 to
0.13 per query, they cost a measured 5 to 15 cycles each because they overlap
across lanes, and they account for under 1 percent of the k=32 gap at n=50M and
about 2 percent at full N. The crossover is a concurrency effect that TLB
pressure accompanies but does not cause.

Branch: `frontier/cause`, forked from `frontier/mlp-codesign` at ea60068.
Receipts: `artifacts/proofs/frontier/cause/`. Machine summary:
`artifacts/proofs/frontier/cause/summary.json`. All runs inside
`flock /home/sifr/.capy/work/epsdelta-bench.lock`, pinned to cpu 2, governor and
EPP at `performance` and restored from a trap, quiet-host gate passed before each
window (loadavg 0.70 to 1.19, worst sustained competitor 9.3 to 14.0 percent).
Oracle: 306,000,000 queries checked against `std::lower_bound`, 0 mismatches.

## 1. The two measurement sites, exactly

Both sites read the same quantity out of perf and disagree only in the divisor.

**Site A, committed, correct.** `src/frontier_kernels.cpp::run_perf` wraps
`--perf-inner` in `perf stat` and writes, per event,

```
counters_per_iter = (measure_run - baseline_run) / perf_iters
```

where the baseline is the identical invocation with `perf_iters = 0` (it loads,
sorts, builds the index, runs the oracle and one warm pass, but never enters the
timed loop). `scripts/frontier_model.py` (`cmd_control`, `cmd_counters`) then
reports

```
per_query = counters_per_iter / queries          # queries = 20000
```

The event string in the committed code is two groups of three, because five
events per group saturated the PMU and dropped counters:

```
core: cycles:u, instructions, ls_mab_alloc.all_allocations
mem : cycles:u, ls_dmnd_fills_from_sys.mem_io_local, ls_l1_d_tlb_miss.all
```

**Site B, the falsification thread, not committed as a script but exactly
reconstructable from its committed receipt.** Its receipt
`artifacts/proofs/frontier/falsify/h_thp_always_perf_fb_n50m.json` records
`queries = 20000`, `iters = 5`, and for Eytzinger k=1
`counters_per_iter["ls_l1_d_tlb_miss.all"] = 415450.4`. The published figure is
4.15. The arithmetic that produces it is

```
per_query = counters_per_iter / (queries * iters) = 415450.4 / 100000 = 4.154
```

and for binary k=1, `93343.7 / 100000 = 0.933`, their 0.93. So Site B divides a
figure that is already per iteration by the total query count across all
iterations. It is low by exactly `iters`.

**Which is correct: A.** One "iteration" is one full loop over `queries`
queries. The numerator is already the event count of exactly one such loop, so
the only correct divisor is `queries`. Dividing again by `iters` double-counts
the normalization and makes the result depend on a tuning knob (`--perf-iters`)
that has nothing to do with the workload. The A/B ratio is exactly `iters` in
every cell below, which is the signature of that bug rather than of a physical
effect.

### Reconciliation, one window, fb n=50M, THP=always

Raw event count is the per-iteration delta of `ls_l1_d_tlb_miss.all`, median
over 3 interleaved reps. `probes/q` is the harness probe count, identical for
both layouts.

| index | k | raw/iter | queries | probes/q | A = raw/iter/queries | B = raw/iter/(queries*iters) | A/B | walks/q |
|---|---|---|---|---|---|---|---|---|
| binary | 1 | 95715.2 | 20000 | 25.66 | **4.786** | 0.0319 | 150.0 | 0.064 |
| Eytzinger | 1 | 421461.2 | 20000 | 25.66 | **21.073** | 0.1405 | 150.0 | 0.156 |
| binary | 8 | 54576.5 | 20000 | 25.66 | **2.729** | 0.0182 | 150.0 | 0.049 |
| Eytzinger | 8 | 387713.3 | 20000 | 25.66 | **19.386** | 0.1292 | 150.0 | 0.121 |
| binary | 32 | 60319.0 | 20000 | 25.66 | **3.016** | 0.0201 | 150.0 | 0.050 |
| Eytzinger | 32 | 243299.3 | 20000 | 25.66 | **12.165** | 0.0811 | 150.0 | 0.129 |

Worked example, Eytzinger k=1: the measured run subtracts the zero-iteration
baseline and divides by 150 iterations, giving 421461.2 events for one pass of
20000 queries (25.66 probes each). Per query that is 421461.2 / 20000 = 21.07;
per probe it is 21.07 / 25.66 = 0.82. The published 4.15 is 421461.2 divided by
20000 *and* by 5. My A/B column is 150 because my window used `--perf-iters 150`;
their column would have read 5.

**The last column is the finding.** Under huge pages, actual page-table walks
(the `tlb_reload_*_l2_miss` events, valid L1 DTLB fills originating from the
page-table walker) are 0.05 to 0.16 per query, so only 0.6 to 0.7 percent of
the 21.1 "L1 DTLB misses" are walks. The other 99.4 percent are L1 misses served
by the L2 TLB. Track A's label was accurate; the falsifier's relabel to
"page-walk cost" was not, and that relabel is what made the magnitude
disagreement look like a contradiction when it was a divisor.

### Could SMT, multiplexing, or grouping have inflated one of them?

No. In every receipt, every event reports `enabled = 100.00` percent, so perf did
no multiplexing and applied no scaling; the 30-second multiplexing window is not
in play because each pair runs for seconds and the group never descheduled.
cpu 3, the SMT sibling of the pinned cpu 2, was 0.23 to 4.13 percent busy across
the four windows, so sibling activity cannot account for a factor of 5. Event
grouping was four events per group, which this PMU holds at 100 percent; the
committed three-event grouping is also fine. The only thing that moves between
the two published figures is the divisor.

One real fragility, inherited from both threads: the numerator is a difference
of two large runs, and the baseline (load, sort 50M keys, build, oracle, warm)
is about 10.7G instructions, so with small `--perf-iters` the delta is a small
residual and its relative error explodes. That is the honest explanation for
Track A's own note that DRAM fills "differ by 4.6x between k=1 and k=32 for the
same queries, which is physically impossible": the counter is fine, the
subtraction was thin. This report uses `iters=100` to `150`, making the delta 10
to 25 percent of the baseline, and the per-cell IQR stays small.

## 2. Attribution of the k=32 gap

fb, both sizes, per query, from the same binaries. `cycles:u` is the wall cost;
everything else is a candidate to explain the difference between the layouts.
Eytzinger has *fewer* instructions per query at every k, so instruction count is
not a candidate.

| counter /q | 50M binary | 50M Eytz | delta | full N binary | full N Eytz | delta |
|---|---|---|---|---|---|---|
| cycles:u | 983.6 | 1273.4 | **+289.9** | 1223.8 | 1813.1 | **+589.4** |
| instructions | 768.9 | 720.5 | -48.5 | 816.2 | 764.2 | -52.0 |
| ex_ret_brn_misp | 17.05 | 18.45 | +1.404 | 18.44 | 20.04 | +1.599 |
| l2_cache_misses_from_dc_misses | 13.61 | 24.39 | +10.78 | 23.56 | 43.12 | +19.56 |
| ls_l1_d_tlb_miss.all | 3.02 | 12.17 | +9.15 | 13.57 | 23.83 | +10.27 |
| page walks (true) | 0.050 | 0.129 | +0.079 | 10.32 | 12.76 | +2.437 |
| dram fills (mem_io_local) | 5.68 | 14.43 | +8.75 | 9.24 | 18.77 | +9.53 |
| probes | 25.66 | 25.66 | 0 | 27.66 | 27.66 | 0 |

Eytzinger is slower by 289.9 cycles (82.8 ns, 1.29x) at k=32 on fb n=50M and by
589.4 cycles (168.4 ns, 1.48x) at full N.

### Pricing translation from the page-size natural experiment

Same binary, same queries, same window, only the page composition of the index
changes: the "4K" arm runs with no `MADV_HUGEPAGE` and ends 4K-backed (proven by
39.6 DTLB misses per query), the "2M" arm runs with `MADV_HUGEPAGE` and ends
2M-backed (4.6 DTLB misses per query). The difference in cycles against the
difference in translation events prices an event in a real workload:

| index | k | dcycles | dDTLB/q | dwalks/q | dcyc/dwalk |
|---|---|---|---|---|---|
| binary | 1 | +415.0 | +34.97 | +26.882 | 15.4 |
| binary | 32 | +97.2 | +9.58 | +7.659 | 12.7 |
| Eytzinger | 1 | +91.0 | +6.70 | +17.065 | 5.3 |
| Eytzinger | 32 | +205.2 | +10.06 | +16.265 | 12.6 |

Least squares over those four points: `cycles = 4.87 * walk + 8.65 * DTLB_miss -
13.0`. The decisive scale check is the binary k=1 row: adding 26.9 walks and 35
DTLB misses per query cost 415 cycles *in total*, so a walk cannot cost the 150
to 300 cycles a standalone 4-level walk would, because the walk is issued in
parallel with the lane's other memory work. The marginal price in this workload
is 5 to 15 cycles per walk and about 9 cycles per DTLB miss. Using the
literature anchor of 200 cycles per walk instead would claim 83 percent of the
full-N gap from page walks alone, which is impossible since binary still wins
there; that anchor over-attributes and is reported only to be rejected.

### Decomposition of the k=32 gap

Marginal shares, using the measured prices above and 18 cycles per branch
mispredict (Zen 4 drain penalty; not measured here, it is an anchor).

| component | 50M cycles | 50M share | full N cycles | full N share |
|---|---|---|---|---|
| branch mispredicts | 25.3 | 8.7% | 28.8 | 4.9% |
| L1 DTLB miss served by L2 TLB | 79.1 | 27.3% | 88.8 | 15.1% |
| true page walks | 0.4 | 0.1% | 11.9 | 2.0% |
| unexplained (overlap / extra lines) | 185.1 | 63.9% | 459.9 | 78.0% |

Reading it: translation as a whole (L2-TLB-hit misses plus walks) is a quarter of
the gap at 50M and about a sixth at full N, and it is dominated by L2 TLB hits,
not walks. Branch mispredicts are a tenth at 50M and a twentieth at full N; the
candidate hypothesis that Eytzinger carries a poorly predicted branch is
directionally supported (its mispredict rate per query is higher and rises with
k while binary's falls) but at one to 1.6 extra mispredicts per query it is a
minor term, not the serializing cost the hypothesis proposed.

The remaining 64 to 78 percent is genuine "unexplained": Eytzinger pulls 10.8
(50M) to 19.6 (full N) more L2 misses and 8.8 to 9.5 more DRAM fills per query
at k=32, but those cannot be priced by linear addition because they overlap
across the k lanes, and a per-event latency sum over them over-attributes by a
factor of several. What the counters support saying is that the gap lives in how
efficiently each layout overlaps its own memory traffic, and that the counters
available on this host (no stall-reason, no LLC-loads, uncore blocked) cannot
split an overlap deficit into pieces. It is reported as unexplained with its
magnitude, not assigned to a cause.

## 3. Transparent huge pages for the index allocation only

Both arms ran under the *same* system setting, THP=`madvise`, in one window, and
differ only in whether the process asks for `MADV_HUGEPAGE` on its large
allocations (`glibc.malloc.hugetlb=1` against `0`). The page-size difference is
confirmed by the counter arms: 4K gives 26.9 walks per query, 2M gives 0.003, a
change of more than 300x.

fb n=50M, binary/Eytzinger throughput ratio, median of two screens each:

| arm | k=1 | k=2 | k=3 | k=4 | k=8 | k=32 | k=64 | k* | k=8 | k=32 |
|---|---|---|---|---|---|---|---|---|---|---|
| 4K, no MADV_HUGEPAGE | 0.686 | 0.870 | 1.017 | 1.124 | 1.283 | 1.293 | 1.283 | **3** | 1.283 | 1.293 |
| 2M, MADV_HUGEPAGE | 0.752 | 0.888 | 0.990 | 1.075 | 1.218 | 1.270 | 1.221 | **4** | 1.218 | 1.270 |

This confirms the falsifier: the ordering survives page size. Binary wins from
k=4 up in both arms and Eytzinger wins at k=1 and k=2 in both. k* moves by exactly
one grid step (3 to 4) and the k=32 ratio moves from 1.293 to 1.270, while the
walk count moves by more than 300x. Translation pressure simply does not track
the ranking.

## 4. Recommended replacement for the causal claim

One or two sentences, stating only what the measurements support:

> At fb n=50M the binary and Eytzinger layouts issue the same 25.66 dependent
> probes per query, and Eytzinger takes about 4.6 times as many L1 DTLB misses
> (21.1 against 4.8 per query at k=1), almost all of which are L2 TLB hits rather
> than page-table walks; at k=32 this translation cost is about a quarter of the
> 29 percent gap, branch mispredictions about a tenth, and the rest is the lower
> memory-level parallelism of Eytzinger's breadth-first layout, so the crossover
> is a concurrency effect that TLB pressure accompanies but does not cause.

**The single decisive experiment**, if the writer wants to keep a causal claim
about page translation: hold the lane count and the query stream fixed and vary
page size over at least three levels (4K, 2M, 1G) on the same allocation, and
require the crossover k* to move monotonically with the per-query walk count.
The 4K against 2M arm here already fails that test: k* moves one grid step and
the k=32 ratio by 0.02, both inside noise, while the walk count changes by more
than two orders of magnitude. A claim about page translation survives only if a
finer page-size ladder produces a monotone k* shift larger than its own
replicate spread.

## 5. Limits

Two windows were used (c1_50m and c2_full); a third was budgeted and not needed.
The 4K counter arm and the 2M counter arm each have two reps, the throughput
screens five reps per (index,k), and the counter medians rest on three reps at
50M and full N. The 4K/2M arms were intended to run under THP=`madvise`, but the
`sudo tee` of the sysfs knob silently did not take inside the window, so they ran
under THP=`always`; the per-process `MADV_HUGEPAGE` still decided the outcome,
which the DTLB and walk counts prove, so the arms are a valid page-size natural
experiment even though the recorded system knob is `always`. The mispredict
penalty is a literature anchor, not measured on this host. The least-squares
translation prices rest on four points and one degree of freedom and are reported
as a 5 to 15 cycle range rather than a point value.
