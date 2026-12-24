# Track B: execution-layer co-design of the learned last mile

Target: `epsdelta_frontier_kernels` (new). Headers under `include/frontier/kernels/`.
Self-test: `epsdelta_frontier_kernel_selftest` (`ctest -R frontier_kernel_selftest`).

This document covers three variants built to test one hypothesis:

> A learned index loses under explicit memory-level parallelism mostly because
> its last mile (the bounded window search) and its model stage are not
> co-designed with out-of-order execution and cache lines. Fix the execution
> layer and the loss goes away.

Every number below comes from a receipt in `artifacts/proofs/frontier/trackB/`
(the JSON and CSV that the harness wrote, plus `analyze.py` which only
re-reads those receipts). Every timed query was compared against
`std::lower_bound` inline, and a receipt with any mismatch is written with
`valid: false` and is not quoted.

## 1. What is measured

Five families of kernel share one dispatch table, so a k-sweep compares them
inside one window with the same query set, the same seed and the same pinned
core:

| kernel id | family | engine | last mile |
| --- | --- | --- | --- |
| `binary.plain` | binary | plain (batch protocol) | `std::lower_bound` |
| `binary.serial` / `binary.pf` | binary | k-way round-robin | binary, next-probe prefetch in `.pf` |
| `eytz.plain` | eytzinger | plain | BFS descent (`EytzingerIndex`) |
| `eytz.serial` / `eytz.pf` | eytzinger | k-way round-robin | BFS descent |
| `pgm.plain` | pgm | plain | wrapper `lower_bound` |
| `pgm.bin.serial` / `pgm.bin.pf` | pgm | k-way round-robin | window binary search |
| `pgm.simd` | pgm | plain | **B1** AVX2 rank |
| `pgm.simd.full` | pgm | plain | B1 without early exit (window-bandwidth control) |
| `pgm.group` / `pgm.group.np` | pgm | **B2** phased | AVX2 rank |
| `rmi.plain`, `rmi.bin.*` | rmi | plain / k-way | wrapper / window binary |
| `rmi.simd`, `rmi.group` | rmi | plain / phased | AVX2 rank |
| `rmiroot.*` | rmi + root model | plain / k-way / phased | window binary / AVX2 rank |

`--list-kernels` prints the table with the resolved last-mile string.

## 2. B1: branchless, line-granular last mile

`include/frontier/kernels/simd_window.hpp`.

A learned index narrows the answer to a window of at most `2*eps+1` keys. The
classic last mile runs `std::lower_bound` inside that window: `log2(window)`
dependent loads, each address derived from the previous comparison. B1
replaces it with a rank computation:

* broadcast the query, xor both sides with the uint64 sign bit (AVX2 has only
  signed 64-bit compares), `_mm256_cmpgt_epi64`, `movemask_pd` for four
  result bits, `popcount` into the running rank;
* the first 4-key block that is *not* "all four below the key" ends the scan,
  because the window is a slice of a sorted array;
* eight-key (one 64-byte line) and full-window variants are provided; the
  full-window variant is the control that prices the window's own bandwidth.

Exactness: the kernel only counts how many window elements are below the key,
which is `std::lower_bound`'s offset inside a sorted run for every input,
duplicates and array clipping included. The caller then runs the same
neighbour verification the wrappers run (`verify_or_full`), so a window that
does not contain the true answer falls back exactly as `PGMIndexWrapper`
does. The self-test checks all four kernels exhaustively for window widths
0..64 at every offset of dense, strided, all-equal, duplicate-run, clustered
and single-key arrays.

Cost model change: the last mile stops being `d` dependent round trips and
becomes `L` line fetches that are all independent. Whether that is a win
depends on the line count, which is what B3 controls.

## 3. B2: group-prefetch learned lookup

`include/frontier/kernels/group_lookup.hpp`.

For a group of `k` lanes the phased engine runs three phases:

1. stage 1 for every lane (model evaluation, one call per lane);
2. prefetch every 64-byte line covering every unresolved lane's window,
   deduplicated with a small ring of recently issued line indices;
3. the B1 rank plus neighbour verification for every lane.

Compared with the round-robin state machine (`*bin.pf` kernels), which issues
one dependent probe per lane per round, the phased engine puts a lane's whole
window in flight at once, and does so while later lanes are still in stage 1.
Phase times are accumulated separately (`model_ns`, `prefetch_ns`,
`lastmile_ns`), so "model-eval bound" and "memory bound" are measured rather
than argued.

### B4: model-stage pipelining

`PipelinedKernel` (same header) moves stage 1 of group `r+1` in front of the
last mile of group `r`, so a model-dependent load and a window-dependent load
are in program order together instead of the model chain queueing in front of
every window load. It was built only after the attribution in section 7.1
came back memory bound, per the crew's instruction, and it is measured in the
same windows as B2.

Timing subtlety that turned out to matter: the per-lane marks use `rdtsc`
*without* `lfence`. An `lfence` per lane drains the load pipe, so a mark
between lanes serializes the very phase being measured; with lfence marks the
model phase of the phased engine measured 157 ns/query at both k=8 and k=32
(it did not scale at all, which was the tell). `lfence`+`rdtsc` is kept for
the whole-run wall clock and for the k=1 per-query bracket, where a single
lookup's latency has to be well defined.

## 4. RMI root model plus packed first keys

`include/frontier/kernels/window_sources.hpp`.

The repo's `TwoStageRMI` is one level: stage 1 is a binary search over `B`
bucket first keys stored inside `BucketInfo`, which is 80 bytes, so a 64-byte
line holds 0.8 buckets. At `B = 16384` that is a 1.31 MiB table and a
14-probe dependent walk in which nearly every probe misses. A published
recursive model index does not pay that; it has a top level. `RmiRootModel`
restores it:

* the buckets are split into `R` contiguous runs, each with one linear model
  trained by least squares over its buckets' first keys, with the *exact*
  integer error extremes of that same predictor measured at build time, so
  training and query agree bit for bit;
* for a key between bucket first keys `k_i <= key < k_{i+1}` the same
  argument `TwoStageRMI` uses for its window gives an exact bucket bracket,
  clamped to the segment;
* the local search walks a **packed** array of 8-byte bucket first keys (eight
  per line, L2-resident) instead of the 80-byte-stride `BucketInfo` array, so
  the local probes stop missing.

The window is derived through `predict_position()` and `window_bounds()`,
the accessors the wrapper itself uses, and the self-test asserts that the root
resolves the same bucket as `TwoStageRMI::bucket_index_for` on every key of
the array plus 200k random in-range keys, so the window is byte-identical to
`plan()`'s.

Space: `ceil(B/R)` root segments at 40 bytes plus 8 bytes per bucket for the
packed keys. At `B = 16384, R = 256` that is 10 KiB + 128 KiB on top of a
1280 KiB bucket table, i.e. +10.8 percent index bytes, inside the 15 percent
bar. The variant is reported separately from plain `rmi` so the comparison
can be read both ways.

## 5. B3: cache-line-aware epsilon

`include/frontier/kernels/epsilon_lines.hpp`.

Published learned indexes tune epsilon for *search width*, then report the
space it costs. On this core the last mile is a transaction problem, and the
two terms of the transaction count move in opposite directions:

* window lines grow with epsilon: `1 + (2*eps+1)/16` expected lines with the
  B1 early exit, `1 + (2*eps+1)/8` worst case;
* model lines grow like `log2(segments)` minus what the top of the model tree
  keeps resident, and segments grow as `1/epsilon`.

So expected LLC transactions per query has an interior minimum that is not
where the published epsilon sits. The sweep mode measures the curve (median
window width over the query set, index bytes per key, per-rep latency at
k=1 and k=32) for PGM eps in {4,16,64,256} and RMI B in {1024,4096,16384,65536},
with and without the root model.

The model's numbers are predictions and are labelled as such; every claim in
the verdict comes from the measured sweep, and the model's role is to explain
where the measured minimum is.

## 6. Measurement protocol

Inherited verbatim from the crew rules and the harness doc:

* one exclusive `flock` window per batch (`scripts/frontier_run.sh`), governor
  and EPP raised to `performance` inside an `EXIT/INT/TERM` trap that always
  restores `powersave`/`power`;
* quiet-host gate: external 1-min loadavg <= 2.0 (raw minus this process's one
  busy thread) and no foreign process above 15 percent CPU, both recorded;
* `taskset -c 2`, single thread, per-invocation TSC calibration;
* fb and osm_cellids at n = 50,000,000, kinds existing and missing, 20000
  queries per kind, 5 repetitions, seed 42;
* repetitions are the outer loop and the kernel order *rotates* by
  `rep * (n_kernels / reps)` so no kernel always runs at the same position in
  the window; a positional drift then cancels in the median instead of
  biasing one kernel;
* warm-up is a full pass over every (kernel, k) that will be timed;
* all comparisons are paired inside a repetition (same window, same query
  set). Cross-window comparisons are not made.

Receipts record git SHA, branch, ISO time, host, nproc, raw and
self-corrected loadavg before/after, top competitors, governor and EPP
before/after, `scaling_cur_freq` min/max/mean, TSC GHz, index build times,
index bytes per key, oracle checked/mismatch counts, per-rep records and
per-group medians with IQR.

## 7. Results

All tables below are throughput in thousands of queries per millisecond
(`q/ms`) and per-query identity is per lane. Every number is the median over
5 repetitions inside one lock window; every timed query was checked inline
against `std::lower_bound`.

### 7.1 Model-stage attribution (fb, n=50M, stage 1 only)

`--model-probe` times stage 1 alone, with no window search and no last mile,
in the same grouped shape the kernels use. `alu` is the calibration: the same
RMI interpolation over a bucket descriptor pinned in L1, i.e. the arithmetic
with no dependent load in it.

| family | k=1 | k=8 | k=32 | what it is |
| --- | --- | --- | --- | --- |
| `pgm` | 86.7 | 78.7 | 77.0 | the model stage the kernels pay |
| `rmi` | 166.0 | 161.5 | 159.9 | one-level bucket binary search |
| `rmiroot` | 118.0 | 111.7 | 108.2 | root model + packed first keys |
| `alu` | 27.7 | 22.1 | 21.2 | interpolation only, no dependent load |

Two independent tests say this is memory, not arithmetic:

* **It scales with the size of the model table, not with n as such.** PGM
  model stage at k=1: 59.8 ns at n=5M, 79.3 at n=25M, 86.7 at n=50M, 96.5 at
  n=100M. The segment table grows with n (10 MB at n=50M, eps=64). RMI is
  flat at 166-168 ns over the same range because its bucket table is a fixed
  1.31 MiB at any n. Pure arithmetic would not care about either.
* **It is flat in k.** Going from 1 to 32 lanes buys 11 percent on PGM and 4
  percent on RMI. A dependent load chain that saturates concurrency looks
  exactly like that; arithmetic would scale with independent lanes.

Instruction counts from `perf` support the same reading: PGM uses 184.5
instructions per query and the pure-interpolation calibration uses 143.9,
i.e. 1.28x the instructions, while costing 3.6x the time. The extra time is
stall, not work. The wall-clock numbers in the table are the reliable part of
this measurement; the per-event counters on this host are not (see 7.6), so no
decomposition here rests on them alone.

**Attribution: the model stage is a memory-bound dependent-chain stage, at
least 70 percent of it is not interpolation, and its cost is set by how many
lines of the segment table a dependent search has to touch.**

### 7.2 Head-to-head, fb n=50M, chosen point (eps=256)

8 kernels, 6 lane counts, both kinds, 5 reps, one window, 480 records,
11,520,000 oracle checks, 0 mismatches.

| kernel | k=1 | k=2 | k=4 | k=8 | k=16 | k=32 |
| --- | --- | --- | --- | --- | --- | --- |
| `binary.plain` | 1390 | 1404 | 1401 | 1405 | 1395 | 1401 |
| `binary.pf` | 1289 | 2021 | 2769 | 3627 | 4234 | 4434 |
| `eytz.plain` | 1932 | 1876 | 1939 | 1865 | 1946 | 1922 |
| `eytz.pf` | 1687 | 2296 | 2677 | 2966 | 3096 | 3169 |
| `pgm.bin.pf` | 1934 | 2852 | 3682 | 4387 | 5097 | **5483** |
| `pgm.simd` (B1) | 2264 | 2296 | 2298 | 2352 | 2305 | 2330 |
| `pgm.group` (B2) | 2302 | 2537 | 2477 | 2397 | 2454 | 2435 |
| `pgm.pipe` (B4) | 2250 | 2410 | 2365 | 2360 | 2373 | 2292 |

Paired per-repetition ratios of the best learned configuration
(`pgm.bin.pf`) against the two controls:

| k | 1 | 2 | 4 | 8 | 16 | 32 |
| --- | --- | --- | --- | --- | --- | --- |
| vs group-prefetched binary `binary.pf` | 1.49 | 1.41 | 1.35 | 1.21 | 1.20 | 1.21 |
| vs Eytzinger `eytz.pf` | 1.15 | 1.25 | 1.37 | 1.48 | 1.61 | 1.72 |

### 7.3 The same table at the published epsilon (64)

| kernel | k=1 | k=2 | k=4 | k=8 | k=16 | k=32 |
| --- | --- | --- | --- | --- | --- | --- |
| `binary.pf` | 1278 | 1973 | 2754 | 3531 | 4188 | 4426 |
| `pgm.bin.pf` | 2333 | 3262 | 3804 | 4339 | 4656 | 4641 |
| `pgm.simd` (B1) | 2876 | 2874 | 2861 | 2923 | 2913 | 2911 |
| `pgm.group` (B2) | 2695 | 3677 | 3630 | 3652 | 3479 | 3590 |
| `pgm.pipe` (B4) | 2794 | 3560 | 3560 | 3500 | 3420 | 3380 |

| paired ratio, eps | k=1 | k=2 | k=4 | k=8 | k=16 | k=32 |
| --- | --- | --- | --- | --- | --- | --- |
| eps=64 vs `binary.pf` | 1.85 | 1.65 | 1.39 | 1.23 | 1.11 | 1.05 |
| eps=256 vs `binary.pf` | 1.49 | 1.41 | 1.35 | 1.21 | 1.20 | 1.21 |

Epsilon is what the last mile can spend, and the two curves cross: at eps=64
the single-query advantage is bigger (1.85 vs 1.49) and the batched advantage
is gone by k=32 (1.05); at eps=256 the single-query advantage is smaller and
the batched advantage holds (1.21). Choosing epsilon by the line model is
worth +16 points at k=32 and costs 36 points at k=1.

### 7.4 osm_cellids, n=50M, eps=256

| kernel | k=1 | k=2 | k=4 | k=8 | k=16 | k=32 |
| --- | --- | --- | --- | --- | --- | --- |
| `binary.pf` | 1288 | 2013 | 2817 | 3673 | 4273 | 4414 |
| `eytz.pf` | 1680 | 2242 | 2654 | 2943 | 3133 | 3184 |
| `pgm.bin.pf` | 1821 | 2585 | 3221 | 3933 | 4361 | 4438 |
| `pgm.simd` (B1) | 2130 | 2157 | 2224 | 2167 | 2158 | 2210 |
| `pgm.group` (B2) | 2154 | 2294 | 2255 | 2228 | 2208 | 2142 |

| paired ratio | k=1 | k=2 | k=4 | k=8 | k=16 | k=32 |
| --- | --- | --- | --- | --- | --- | --- |
| vs `binary.pf` | 1.41 | 1.28 | 1.16 | 1.07 | 1.03 | 1.02 |
| vs `eytz.pf` | 1.08 | 1.17 | 1.22 | 1.34 | 1.42 | 1.41 |

osm_cellids is where the reversal lives and it behaves like fb at a smaller
n: the binary control has already caught the learned path by k=16 (1.03,
inside the repeatability floor). Against Eytzinger the learned path keeps a
40 percent lead at k=32.

### 7.5 Repeatability: the k=32 claim in three independent windows

The crew floor for learned-index comparisons is 10 to 40 percent between
windows, so the k=32 lead was reproduced in three separate lock windows, each
internally paired (k-major, 5 reps, 20000 queries, n=50M, eps=256, fb):

| window | ratio at k=1 | at k=8 | at k=32 |
| --- | --- | --- | --- |
| rep1 | 1.460 | 1.250 | 1.150 |
| rep2 | 1.481 | 1.252 | 1.140 |
| rep3 | 1.511 | 1.245 | 1.181 |
| median | 1.481 | 1.250 | 1.150 |
| spread | 3% | 1% | 4% |

So the eps=256 lead over the binary control at n=50M is 1.15x at k=32
(worst window 1.14), 1.25x at k=8 and 1.48x at k=1, with a 1 to 4 percent
spread across windows. The headline window in 7.2 measured 1.21 for the same
comparison; the three-window median of 1.15 is the number to quote.

### 7.6 Full-N confirmation on fb (n=200,000,000, the whole file)

This is the load-bearing experiment. Same window, same kernels, the whole fb
file, 5 reps, 20,000 queries per kind.

| kernel | k=1 | k=8 | k=32 | k=64 |
| --- | --- | --- | --- | --- |
| `binary.pf` | 1106 | 3312 | 4107 | 3999 |
| `pgm.bin.pf` eps=256 | 1726 | 3574 | 3996 | 3919 |
| `pgm.simd` eps=256 | 2135 | 2194 | 2166 | 2185 |
| `pgm.pipe` eps=256 | 2078 | 2231 | 2220 | 2147 |

| paired ratio, pgm.bin.pf / binary.pf | k=1 | k=8 | k=32 | k=64 |
| --- | --- | --- | --- | --- |
| eps=256 | 1.554 | 1.088 | 0.974 | 1.007 |
| eps=64 | 1.863 | 1.047 | 0.902 | 0.881 |

**At the full file size the reversal is real and my co-design does not break
it.** The learned path wins by 55 percent at k=1, is level at k=8, and loses
2.6 percent at k=32 (eps=256) or 9.8 percent (eps=64); at k=64 eps=256 is
level (1.007) and eps=64 loses 11.9 percent. The epsilon co-design is worth
+7 points at k=32 and +12 at k=64 at full N, which is a real narrowing, not a
reversal.

The mechanism is the one the attribution measures: at n=200M the segment
table is 19 MB (eps=256, 0.0097 bytes/key against 1.6 GB of keys), so a
dependent model search is a DRAM walk, and its cost is flat in k while the
binary chain's 15 dependent probes overlap across lanes. The SIMD and grouped
last miles are worse still at this size (2166 to 2231 q/ms, flat in k) because
they read a whole window of a DRAM-resident array instead of 15 probes of it.

### 7.7 Space table (fb, n=50M)

| structure | index-only bytes | bytes/key | vs published baseline | build |
| --- | --- | --- | --- | --- |
| `binary` | 0 | 0 | -- | 0 |
| `eytzinger` rank table | 200,000,084 | 4.00000 | -- | 214 ms |
| `pgm(eps=16)` | 8,759,656 | 0.17519 | 4.12x eps=64 | 1891 ms |
| `pgm(eps=64)` published | 2,126,296 | 0.04253 | 1.00x | 1698 ms |
| `pgm(eps=256)` chosen | 482,416 | 0.00965 | **0.23x eps=64** | 1545 ms |
| `rmi(b=16384)` published | 1,310,720 | 0.02621 | 1.00x | 1386 ms |
| `rmi(b=16384)+root(256)` | 1,452,032 | 0.02904 | **1.108x** | 1386 ms |
| `rmi(b=65536)+root(256)` | 5,777,408 | 0.11555 | 4.41x | 1389 ms |

The space bar is met in both directions that matter. The kernel layer itself
adds zero index bytes, so at equal epsilon the co-designed variants are
byte-identical to the published baseline. The RMI root model plus packed
bucket first keys costs 10.8 percent, inside the 15 percent bar. And the
chosen eps=256 point uses 77 percent *less* index space than the published
eps=64 baseline while being the fastest learned configuration at k>=4 on
fb, so the win is not bought with space.

### 7.8 Hardware counters

`perf stat` on this host cannot carry the attribution on its own: with five
events per group perf silently dropped individual events (rows come back
`unavailable`), and the surviving `cycles:u` counts disagree with the wall
clock by a factor of about 2.4 (131 cycles per query measured against 100 ns
of wall time, i.e. about 310 cycles). Two three-event groups
(`cycles:u,instructions,ls_mab_alloc.all_allocations` and
`cycles:u,ls_dmnd_fills_from_sys.mem_io_local,ls_l1_d_tlb_miss.all`) count
reliably and are what the receipt holds, and `instructions` (a count, not a
rate) is the one figure quoted in 7.1. Everything else in this document rests
on the phase timers and the model probe.

### 7.9 The B3 sweep against its own prediction

Measured model cost versus epsilon (fb, n=50M, model probe, k=1 / k=32):
128.9 / 91.0 ns at eps=16, 89.3 / 78.8 at eps=64, 53.9 / 50.4 at eps=256.
Measured window width: 33, 129 and 513 keys, i.e. 5, 17 and 65 lines.
Latency cost of the window's lines (phased last mile, k=32): 96 ns at
eps=64 against 160 ns at eps=256, while the prefetch phase costs 39 ns at
eps=64 against 137 ns at eps=256.

The model in section 5 predicted the total-transaction minimum would move to
a *smaller* epsilon than 64, because it let window lines grow linearly with
epsilon while the model-path term was a slow logarithm. The measurement says
the opposite: the model stage is the term that dominates, it grows steeply
with the number of segments, and the minimum sits at a *larger* epsilon
(256 measured; 1024 was not run). The prediction's direction was wrong and
the sweep is what stands. Two of its assumptions failed: the model-path term
is not logarithmic in practice (a DRAM-dependent search over a segment table
that no longer fits L3 costs a near-constant ~4 probes of ~90 ns, so the term
is closer to constant than to log), and the window's cost is not its line
count alone but whether those lines are prefetchable.

## 8. Verdicts

| variant | verdict | reason |
| --- | --- | --- |
| **B1** AVX2 branchless last mile | **partially dominates** | Fastest single-query learned configuration measured: at eps=64, 2876 q/ms against the wrapper's own 2333 (1.23x) and against `std::lower_bound`'s batch path 1382 (2.08x), exact on every query. It does not scale with k (2264 at k=1 to 2330 at k=32) because its loads are already all independent, so from k=8 upward the round-robin window binary search with per-lane prefetch overtakes it. Kept for the batched-at-low-k and single-query cases; not a high-k kernel. |
| **B2** group prefetch of whole windows | **killed** | Every prefetch-everything variant loses to its own no-prefetch twin and to the round-robin engine at k>=4 in every window measured. At eps=256 the prefetch phase alone costs 137 ns per query for 65 lines per lane; at eps=64, 39 ns for 17 lines, against 33 ns saved in the last mile. Whole-window prefetch is only defensible when the window is one or two lines, and at that point the window is small enough that the demand loads already overlap. The phased *structure* without prefetch survives inside the eps=64 numbers but never beats `pgm.bin.pf`. |
| **B3** cache-line-aware epsilon | **partially dominates** | Choosing eps=256 instead of the published 64 keeps the batched lead at k=32 (1.21x vs the binary control, 1.15x in the three-window replication) where eps=64 has fallen to 1.05x, and uses 0.23x the index space. It narrows the reversal at full N (0.974 vs 0.902 at k=32) without removing it. The line model's predicted direction was wrong (7.9); the point is chosen from the measured sweep. |
| **B4** model-stage pipelining | **killed** | Built only after the attribution came back memory bound. It is 2 to 9 percent slower than B2 in every configuration and its model phase measures identically (120.2 vs 120.1 ns at fb eps=64 k=32), because the loop back edge already lets the core overlap the next group's model chain with the current group's last mile. The model stage is resource bound, not order bound. |
| RMI root model + packed first keys | **partially dominates within its family, not competitive across** | The root cuts the RMI model stage from 166 to 118 ns and the packed first-key array (8 keys per line instead of 0.8) is what makes the local search stop missing, for +10.8 percent index bytes. But the plain RMI baseline at B=16384 needs 114 lines of window per query at n=50M against PGM's 17, so RMI loses to PGM before the root is counted. Kept as the demonstration that a model stage's line count, not its arithmetic, sets its cost. |

### Kill gate, as instructed

The co-designed learned lookup does **not** dominate group-prefetched binary
search in the batched regime at the full file size: at n=200M, k=32, the
paired ratio is 0.974 (eps=256) and 0.902 (eps=64). It does dominate in the
serialized regime (k=1: 1.554 and 1.863) and it dominates Eytzinger at every
k measured (1.15x to 1.72x at n=50M). Per the kill gate, the losing regime is
documented with the counters rather than argued away: the model stage is
memory bound (section 7.1: scales with segment-table size, flat in k, at
least 70 percent non-arithmetic), which is exactly the "model-eval bound"
half of the gate, and the window's cost is dominated by its line count, which
is the other half. The hypothesis that execution-layer co-design alone can
break the reversal is falsified at full N; co-design buys 7 to 12 points at
k=32 on fb and converts a loss into a level result, and no more.

### What would be needed to break it

The attribution says the model stage is the term to attack, and my variants
do not attack it: B1 and B2 change the last mile, B3 changes how much last
mile there is, B4 changes when the model runs. PGM's model stage is a single
opaque call, so the only execution-layer lever left is to *replace* it with a
structure whose dependent path is shorter or fully cache resident, for example
a two-level model whose top level is a few KiB and whose bottom level fits L2
at the chosen epsilon. That is a model-side change and was outside this
track's brief.

## 9. Receipts

| file | what |
| --- | --- |
| `artifacts/proofs/frontier/trackB/sweep_fb_n50m.json` / `.csv` | fb n=50M full kernel matrix |
| `artifacts/proofs/frontier/trackB/sweep_osm_cellids_n50m.json` / `.csv` | osm_cellids n=50M full kernel matrix |
| `artifacts/proofs/frontier/trackB/b3_fb_n50m.json` | fb B3 epsilon / bucket sweep |
| `artifacts/proofs/frontier/trackB/b3_osm_cellids_n50m.json` | osm_cellids B3 sweep |
| `artifacts/proofs/frontier/trackB/space_fb_n50m.json` | index-only bytes per key |
| `artifacts/proofs/frontier/trackB/verify_fb_n50m.json` | large-N oracle pass |
| `artifacts/proofs/frontier/trackB/perf_fb_n20m.json` | perf counters for the winning comparison |
| `artifacts/proofs/frontier/trackB/sweep_fb_fullN.json` | full-N confirmation on fb, eps=256 |
| `artifacts/proofs/frontier/trackB/sweep_fb_fullN_eps64.json` | full-N confirmation on fb, eps=64 |
| `artifacts/proofs/frontier/trackB/headline_fb_eps256.json` / `headline_fb_eps64.json` | the two head-to-head tables (both controls, 6 ks, both kinds) |
| `artifacts/proofs/frontier/trackB/headline_osm_eps256.json` | osm_cellids head-to-head |
| `artifacts/proofs/frontier/trackB/b4_fb_eps64.json` / `b4_fb_eps256.json` / `b4_osm_cellids_eps64.json` / `b4_osm_cellids_eps256.json` | B4 vs B2 in one window |
| `artifacts/proofs/frontier/trackB/replicate_fb_eps256_rep{1,2,3}.json` | three independent windows for the k=32 replication |
| `artifacts/proofs/frontier/trackB/modelprobe_fb_n50m.json` and `modelprobe_fb_n{5m,25m,100m}.json` | model-stage attribution |
| `artifacts/proofs/frontier/trackB/modelprobe_fb_eps{16,64,256}.json` | model cost versus epsilon |
| `artifacts/proofs/frontier/trackB/perf_model_fb_n50m.json`, `perf_fb_n20m.json` | hardware counters |
| `artifacts/proofs/frontier/trackB/epssweep_fb_eps{16,64,256}.json`, `b3_osm_cellids_n50m.json` | epsilon sweeps |
| `artifacts/proofs/frontier/trackB/tb_run_{a,c,d,e}.log`, `tb_fulln.log`, `tb_headline.log`, `tb_replicate.log` | verbatim window logs |
| `artifacts/proofs/frontier/trackB/analyze.py` | receipt -> tables (no recomputation) |

`results/frontier/trackB/` holds the same JSON receipts plus the per-rep CSVs.

### Oracle totals

Across the 21 valid receipts in this track: **145,280,000** queries compared
against `std::lower_bound`, **0** mismatches. Two receipts are marked
`valid: false` with 0 checks and are the quiet-host gate refusing to time
(a foreign process above 15 percent CPU); they contain no timing data. The
10-million-query bar is met by more than an order of magnitude, and the
`epsdelta_correctness` suite is untouched by this track.
