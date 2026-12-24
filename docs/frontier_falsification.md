# Adversarial falsification of the crossover and scale claims

This document tries to break four claims made by Track A and Track B. It was
written after reading their write-ups, and it repeats their experiments with
three changes that their own protocols did not include: the k grid is swept in a
fixed shuffled order instead of ascending, the index order is reversed in
alternate windows, and every experiment is repeated in five lock windows before
it is quoted. Two experiments that the committed CLIs cannot express (Zipfian and
hot-set query skew, and an explicit between-trial cache flush) run in a small
independent driver, `scripts/falsify_skew.cpp`, which reuses the committed
steppers from `include/frontier/stepper.hpp` and the committed indexes, and
which is validated against the committed harness in section 2.

Everything below was produced at git 30c2fc1, branch `frontier/falsify`, inside
single `flock` windows, governor and EPP at `performance` and restored from a
trap. Receipts are in `artifacts/proofs/frontier/falsify/`, window logs in
`artifacts/proofs/frontier/falsify/windows/`. No number in this document was
copied from Track A or Track B.

## 0. Verdicts

| claim | verdict | the number that decides it |
| --- | --- | --- |
| **C1** binary overtakes Eytzinger at k*=3 on all four datasets at n=50M and at k*=2 at full N, because Eytzinger takes ~20.7 L1-DTLB misses per query against binary's 4.5 | **survives in the ordering, weakened in the constants** | Binary/Eytzinger throughput ratio crosses 1.0 between k=2 and k=3 in all 20 dataset-windows at n=50M (median 0.97 to 1.01 at k=2, 1.13 to 1.15 at k=3) and reaches 1.07 at k=2 at full N. But the crossover position is workload- and size-dependent: with Zipf s=0.99 or a 1 percent hot set it moves to k=2 (and to k=1 for a spread hot set), and at n<=1M there is no crossover at all (k=1 ratio 1.02). The quoted DTLB numbers do not reproduce: I measure 4.15 against 0.93 per query on fb at n=50M, the claimed 4.6x ratio but 5x lower absolute counts, and under 4K pages binary becomes the page-walk-heavy layout (7.40 against 5.26). |
| **C2** at full N the learned advantage collapses on fb (PGM over binary 1.64x at k=1 to 1.03x at k=64, inside noise) | **survives** | 5 windows, PGM/binary median 1.675 at k=1 falling monotonically to 1.031 at k=64, window range at k=64 0.985 to 1.068, one window with binary ahead. The claim's own numbers (1.64, 1.03) are reproduced to two decimal places. |
| **C3** at full N on fb the best co-designed learned config (eps=256) is level with group-prefetched binary at k=32, ratio 0.974, after narrowing from 0.902 at eps=64 | **survives, as a tie** | 5 windows, 10 receipts: eps=256 pgm.bin.pf/binary.pf at k=32 median **1.023** (range 1.003 to 1.031), eps=64 median **0.904** (0.899 to 0.915). The 0.974 in the Track B table is 5 points below my median but inside the same noise band; the narrowing from eps=64 to eps=256 is real and larger than claimed (+12 points against their +7). |
| **C4** the crossover is caused by page/TLB locality, not chain depth, which is 25.66 probes for both layouts | **half survives, half refuted** | Chain depth is exactly equal in every window: 25.66 probes per query for both layouts at n=50M and 27.66 at n=200M. The causal half fails. Under 2MB huge pages binary still overtakes Eytzinger (k=2 to k=3) and still wins 1.43x at k=8, against 1.56x with 4K pages, so page walks account for about a third of the late-k gap and are not necessary for the crossover. And under 4K pages the layout with more TLB misses per query is binary (7.40 against 5.26), which is also the layout that wins: TLB misses per query do not order these two layouts. |

The short version: the two empirical claims about the k* locations and the two
scale claims hold up under interleaved k order, five windows, cold caches and
skewed queries. The mechanism claim does not: the crossover is real, chain depth
is genuinely not the discriminator, but page-walk counts are neither sufficient
nor even monotone in the ranking.

## 1. Protocol actually used

* Windows: 29, each one exclusive `flock` acquisition on
  `/home/sifr/.capy/work/epsdelta-bench.lock` by `scripts/falsify_window.sh`,
  which also raises governor and EPP to `performance` inside an EXIT/INT/TERM
  trap and records loadavg, frequency and the top CPU consumers before and after.
  The full log is in section 8.
* k order: `1,64,2,32,3,16,4,8` in every window, never ascending, so a
  monotone drift inside a window cannot favour high or low k.
* Index order: `binary,eytzinger,pgm` in odd windows and the reverse in even
  windows, because the committed harness builds one index list and loops
  index-major inside a repetition. Track B rotated kernels per repetition;
  Track A did not, so this is the control Track A was missing.
* Repeats: 5 interleaved repetitions inside each window and 5 windows per
  claim; every quoted number is a median over windows with min/max and IQR
  shown.
* Oracle: every timed query checked inline against `std::lower_bound`. Totals
  in section 7.
* Cold arm: `scripts/falsify_skew.cpp --cold-buffer-mb 64 --no-warmup` streams
  a 64 MiB buffer through cache between repetitions so each repetition starts
  with a cold LLC, plus three process-cold harness starts after
  `echo 3 > /proc/sys/vm/drop_caches`.
* Two invalid receipts were produced by the quiet-host gate refusing to time
  (external loadavg 2.11 after a burst of back-to-back windows) and were rerun;
  one receipt with 12 noisy groups was rerun and replaced. No receipt quoted
  here has `valid: false` or any `noisy` group.

## 2. The skew driver is a valid instrument

The committed harness draws queries uniformly over array positions and has no
distribution switch, so Zipfian, hot-set and worst-gap query skew cannot be
expressed through its CLI. `scripts/falsify_skew.cpp` therefore rebuilds the
smallest measurement loop around the committed steppers, changing only how
queries are drawn and what happens between repetitions. To show it measures the
same thing, here is the same configuration in both instruments, same window
(w0_validation), fb at n=50M, uniform queries, binary over Eytzinger:

| k | 1 | 2 | 3 | 4 | 8 | 16 | 32 | 64 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| harness, committed code | 0.738 | 0.991 | 1.134 | 1.242 | 1.411 | 1.468 | 1.438 | 1.461 |
| driver, committed steppers | 0.751 | 0.924 | 1.106 | 1.157 | 1.335 | 1.370 | 1.342 | 1.376 |

Same crossover location, ratios within 2 to 9 percent of each other, absolute
throughputs within 6 percent (driver 1273 q/ms against harness 1200 q/ms at
k=1). The driver is used below only for comparisons between two arms of the
driver, never to contradict a harness number.

## 3. C1: the layout crossover and its location

### 3.1 n = 50M, four datasets, five windows

Binary over Eytzinger throughput ratio, serialized shape, existing keys. Each
row is one lock window: index order forward in a1/a3/a5, reversed in a2/a4. The
crossover k* is the smallest k whose ratio exceeds 1.0.

| dataset | k=1 | k=2 | k=3 | k=4 | k=8 | k=16 | k=32 | k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| books median | 0.733 | 0.988 | 1.132 | 1.243 | 1.401 | 1.449 | 1.468 | 1.464 |
| books min/max | 0.730/0.737 | 0.969/1.002 | 1.100/1.164 | 1.222/1.270 | 1.393/1.418 | 1.430/1.466 | 1.435/1.473 | 1.440/1.487 |
| fb median | 0.749 | 0.980 | 1.143 | 1.228 | 1.417 | 1.457 | 1.478 | 1.469 |
| fb min/max | 0.721/0.751 | 0.970/1.011 | 1.117/1.165 | 1.220/1.245 | 1.386/1.425 | 1.441/1.487 | 1.437/1.502 | 1.444/1.498 |
| osm_cellids median | 0.741 | 0.974 | 1.126 | 1.224 | 1.407 | 1.463 | 1.461 | 1.470 |
| osm_cellids min/max | 0.727/0.743 | 0.968/1.008 | 1.117/1.139 | 1.222/1.288 | 1.394/1.426 | 1.443/1.484 | 1.434/1.468 | 1.455/1.484 |
| wiki_ts median | 0.754 | 0.992 | 1.146 | 1.231 | 1.417 | 1.465 | 1.453 | 1.454 |
| wiki_ts min/max | 0.750/0.766 | 0.973/1.007 | 1.134/1.151 | 1.221/1.265 | 1.398/1.438 | 1.427/1.471 | 1.432/1.485 | 1.441/1.492 |

20 dataset-windows, all 20 cross between k=2 and k=3, none flips back, the
per-k IQR is 1 to 2 percent. Track A's k*=3 at n=50M is confirmed, and it is
not an artifact of ascending k order or index position: reversing the index
order (a2, a4) moves nothing outside the noise band.

### 3.2 Full N = 200M

| dataset | k=1 | k=2 | k=3 | k=4 | k=8 | k=16 | k=32 | k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| fb, 5 windows median | 0.767 | 1.074 | 1.294 | 1.437 | 1.600 | 1.689 | 1.704 | 1.755 |
| fb window range at k=2 | 0.951 to 1.095 | | | | | | | |
| osm_cellids, 1 window | 0.764 | 1.098 | 1.286 | 1.395 | 1.617 | 1.719 | 1.754 | 1.793 |

At full N the crossover comes earlier than at 50M: 4 of 5 fb windows cross at
k=2 (median ratio 1.074) and the fifth (b5) crosses at k=3 (0.951 at k=2). All
five windows have binary ahead by k=3 by at least 11 percent. The single
osm_cellids full-N window crosses at k=2 as well. So "k*=2 at full N" is
reproduced in 4 of 5 fb windows and in the osm window; the honest statement is
k* = 2 or 3 at full N with binary always ahead by k=3.

The magnitude at full N is larger than Track A reported: binary is 1.76x
Eytzinger at k=64 here, against the 2.04x implied by their absolute table, so
my window mix gives a somewhat smaller late-k gap than theirs while keeping the
same ordering.

### 3.3 The crossover location is not distribution-free

This is where C1 weakens. Same n (50M), same fb data, same steppers, only the
query distribution changes. Ratios are driver medians over 5 repetitions, two
windows each (f1, f2), which agree within 4 percent.

| distribution | k=1 | k=2 | k=3 | k=4 | k=8 | k=32 | k=64 | k* |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| uniform (control) | 0.772 | 0.940 | 1.091 | 1.187 | 1.305 | 1.358 | 1.371 | 3 |
| Zipf s=0.7 | 0.804 | 0.975 | 1.139 | 1.208 | 1.339 | 1.373 | 1.340 | 3 |
| Zipf s=0.99 | 0.912 | 1.036 | 1.114 | 1.195 | 1.238 | 1.220 | 1.245 | 2 |
| 1 percent hot set, 50 percent of queries | 0.835 | 1.010 | 1.156 | 1.209 | 1.349 | 1.363 | 1.387 | 2 to 3 |
| 1 percent hot set spread over three bands | 1.050 | 1.167 | 1.268 | 1.344 | 1.400 | 1.366 | 1.396 | 1 |

Eytzinger's k=1 advantage shrinks from 23 percent (uniform) to 9 percent under
Zipf s=0.99 and disappears entirely when the hot set is spread over the start,
middle and end of the key range: there binary leads from k=1. The direction of
the crossover never reverses, but its location moves by up to two grid steps and
under the spread-hot workload there is no crossover to locate.

The same skew also changes the learned comparison, which is context for C2:

| distribution | PGM/binary at k=1 | at k=8 | at k=64 |
| --- | --- | --- | --- |
| uniform | 1.79 | 1.35 | 1.24 |
| Zipf s=0.7 | 1.60 | 1.25 | 1.19 |
| Zipf s=0.99 | 1.29 | 1.08 | 1.05 |
| 1 percent hot set | 1.52 | 1.27 | 1.17 |
| spread hot set | 1.14 | 1.10 | 1.10 |

Under realistic skew the learned index's single-query advantage at n=50M falls
from 1.8x to 1.1 to 1.3x, and its batched advantage from 1.2 to 1.35x to about
1.05 to 1.10x. Track A's learned-index ratios are uniform-workload ratios.

### 3.4 The crossover needs a large structure

fb at five sizes, one window (d1_scaling), serialized, binary/Eytzinger:

| n | k=1 | k=2 | k=3 | k=8 | k=64 | binary gain k1 to k64 | Eytzinger gain k1 to k64 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 100k | 1.022 | 1.016 | 1.030 | 1.170 | 1.050 | 1.23 | 1.19 |
| 1M | 1.017 | 1.076 | 1.183 | 1.245 | 1.358 | 1.68 | 1.26 |
| 4M | 0.853 | 1.130 | 1.249 | 1.401 | 1.492 | 1.98 | 1.13 |
| 16M | 0.803 | 1.025 | 1.156 | 1.428 | 1.506 | 2.28 | 1.21 |
| 50M | 0.758 | 1.045 | 1.174 | 1.445 | 1.476 | 2.41 | 1.24 |

At 100k and 1M keys the whole array is L2/L3 resident and Eytzinger's k=1
advantage is gone (ratio 1.02, binary marginally ahead), so there is no
crossover to speak of. The 26 to 28 percent k=1 advantage that Track A reports
only exists once the structure stops fitting in the last-level cache. That is
consistent with a memory-side cause but, as section 6 shows, not specifically
with page-walk counts.

## 4. C2: the learned advantage collapse at full N

PGM over binary, serialized, existing keys, fb at n=200M, five windows:

| window | k=1 | k=2 | k=3 | k=4 | k=8 | k=16 | k=32 | k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| b1 | 1.599 | 1.358 | 1.213 | 1.196 | 1.106 | 1.020 | 1.001 | 0.985 |
| b2 | 1.969 | 1.565 | 1.374 | 1.296 | 1.196 | 1.116 | 1.089 | 1.068 |
| b3 | 1.571 | 1.393 | 1.258 | 1.209 | 1.123 | 1.080 | 1.014 | 1.016 |
| b4 | 1.908 | 1.596 | 1.399 | 1.330 | 1.202 | 1.108 | 1.103 | 1.043 |
| b5 | 1.675 | 1.409 | 1.313 | 1.271 | 1.183 | 1.119 | 1.098 | 1.031 |
| **median** | **1.675** | **1.409** | **1.313** | **1.271** | **1.183** | **1.108** | **1.089** | **1.031** |
| IQR | 0.240 | 0.140 | 0.096 | 0.077 | 0.024 | 0.030 | 0.072 | 0.032 |

The collapse is monotone in k in every one of the five windows, the k=1 ratio
is noisy across windows (1.57 to 1.97, the 10 to 40 percent learned-index
repeatability band the crew recorded), and the k=64 ratio is 1.031 with a
window range that straddles 1.0 (0.985 to 1.068). C2 survives as stated,
including its two headline numbers. What it does not support is the stronger
reading that the learned index *loses* at full N in this regime: at k=64 the
median is still 3 percent in PGM's favour and only one of five windows puts
binary ahead.

Absolute throughput at full N, medians over the five windows (M queries per
second, existing keys): binary 1.04, 1.58, 1.93, 2.13, 2.45, 2.66, 2.71, 2.73
for k = 1, 2, 3, 4, 8, 16, 32, 64; PGM 1.85, 2.35, 2.64, 2.73, 2.89, 2.89,
2.88, 2.87. Eytzinger 1.35, 1.47, 1.49, 1.48, 1.51, 1.55, 1.54, 1.56: at full N
Eytzinger does gain about 15 percent from 64 lanes in flight, against the
"exactly zero" claim in Track A section 8.2 (their 1.38 to 1.40). That is a
detail of their text, not of my four claims, but it is a number they state and
it does not reproduce.

## 5. C3: the co-designed learned config at full N

`epsdelta_frontier_kernels`, fb at n=200M, `pgm.bin.pf` over `binary.pf`,
serialized existing keys, five windows with two receipts per epsilon and
window (eps=256 and eps=64 interleaved A/B/A/B inside the window), 10 receipts:

| window | eps=256 at k=1 | at k=8 | at k=16 | at k=32 | at k=64 | eps=64 at k=32 | at k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| c1 | 1.613 | 1.115 | 0.981 | 1.026 | 1.003 | 0.915 | 0.911 |
| c2 | 1.649 | 1.146 | 1.088 | 1.023 | 0.988 | 0.904 | 0.917 |
| c3 | 1.639 | 1.147 | 1.048 | 1.003 | 0.998 | 0.899 | 0.913 |
| c4 | 1.628 | 1.156 | 1.064 | 1.023 | 1.028 | 0.911 | 0.933 |
| c5 | 1.617 | 1.150 | 1.049 | 1.031 | 1.019 | 0.901 | 0.910 |
| **median** | **1.628** | **1.147** | **1.049** | **1.023** | **1.003** | **0.904** | **0.913** |
| IQR | 0.022 | 0.012 | 0.030 | 0.008 | 0.020 | 0.010 | 0.010 |

C3 survives. At k=32 the eps=256 config is level with group-prefetched binary
(1.023 against Track B's 0.974, both inside the 1 to 4 percent layout noise
band), at k=64 it is 1.003 (Track B measured 1.007), and eps=64 loses by about
10 percent at k=32 (0.904, Track B 0.902). The narrowing from eps=64 to eps=256
is +12 points at k=32 here against +7 claimed, so if anything Track B
understated it. Absolute values at k=32, eps=256: pgm.bin.pf 4.14 Mq/s against
binary.pf 4.06 Mq/s in my windows, and 3.70 against 4.03 at eps=64.

The one place I would push back on Track B's wording: their ratio 0.974 is a
single-window number from a configuration whose own three-window replication
(section 7.5) gave 1.15 at n=50M while the headline window gave 1.21. Across my
five windows the full-N k=32 ratio is 1.003 to 1.031, so the defensible claim is
"level", not "level to 2.6 percent behind".

## 6. C4: the mechanism

### 6.1 Chain depth (survives exactly)

Probes per query from the harness records, identical in every repetition and
every window:

| n | binary | Eytzinger | PGM |
| --- | --- | --- | --- |
| 50M | 25.66 | 25.66 | 9.04 |
| 200M | 27.66 | 27.66 | 9.04 |

Equal dependent-probe counts at both sizes, exactly as Track A says. So the
crossover cannot be explained by chain depth, and that half of C4 stands.

### 6.2 TLB misses (the quoted numbers do not reproduce)

`--perf`, fill group, fb at n=50M, `ls_l1_d_tlb_miss.all` per query, 100000
queries per pair, two counter pairs per configuration, two windows per arm:

| arm | binary k=1 | binary k=32 | Eytzinger k=1 | Eytzinger k=32 |
| --- | --- | --- | --- | --- |
| THP=always, window h1 | 0.93 | 0.52 | 4.15 | 2.31 |
| THP=always, window h5 | 0.89 | 0.57 | 4.12 | 2.23 |
| THP=never, window h2 | 7.40 | 2.60 | 5.26 | 4.60 |
| THP=never, window h4 | 7.99 | 2.43 | 5.59 | 4.28 |

The ratio Eytzinger/binary at k=1 under huge pages is 4.5, which is Track A's
claimed 20.7/4.5 ratio, but the absolute level is 5x lower than the numbers in
their table. I cannot reproduce 20.7 and 4.5 misses per query at all, on either
page configuration. Under 4K pages the sign of the asymmetry reverses at k=1:
binary takes more page walks than Eytzinger (7.4 against 5.3) and is still the
faster layout from k=2 up.

`cycles:u` came back `unavailable` in every perf pair in both arms, and
`ls_dmnd_fills_from_sys.ext_cache_local` returned 0 after baseline subtraction,
so I cannot reproduce Track A's DRAM fill counts (32.21 against 24.76) either.
Those two events are logged verbatim in the receipts.

### 6.3 The decisive perturbation: page size

Same binary, same config, same window structure, only the kernel's page
composition changes (`/sys/kernel/mm/transparent_hugepage/enabled`, restored
after every window). fb at n=50M, binary/Eytzinger throughput ratio:

| arm | k=1 | k=2 | k=3 | k=8 | k=16 | k=32 | k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 2MB pages, h1 | 0.758 | 1.013 | 1.187 | 1.382 | 1.446 | 1.478 | 1.494 |
| 2MB pages, h3 | 0.759 | 1.040 | 1.126 | 1.433 | 1.438 | 1.437 | 1.474 |
| 2MB pages, h5 | 0.753 | 1.033 | 1.170 | 1.429 | 1.412 | 1.469 | 1.485 |
| 4KB pages, h2 | 0.688 | 1.058 | 1.242 | 1.583 | 1.583 | 1.596 | 1.578 |
| 4KB pages, h4 | 0.674 | 1.007 | 1.213 | 1.546 | 1.606 | 1.615 | 1.613 |

Reading this table: page-walk pressure is real and the crossover is sensitive
to it. Moving from 2MB to 4KB pages makes Eytzinger's k=1 advantage grow from
24 percent to 32 percent and binary's late-k advantage grow from 1.43x to
1.56x at k=8, with the crossover still between k=2 and k=3. So page walks
account for roughly a third of the late-k gap, and for part of the k=1 gap.

What this refutes is the *sufficiency* half of C4. With 2MB pages, Eytzinger's
page-walk cost is 4.15 against binary's 0.93, and Eytzinger still loses by 40
percent at k=8. Under 4K pages, binary has 40 percent *more* page walks than
Eytzinger at k=1 and wins by 21 percent at k=3. There is no reading of these two
facts in which the TLB-miss count per query is what determines the ranking. The
ranking tracks how well a layout's dependent chain can be overlapped across
lanes, which is the thing BFS does badly here, and page walks are one of the
costs that gets overlapped.

### 6.4 Cold caches do not move the verdict

Section 3 and the driver both use warm caches, so I ran the cold arm. Driver,
uniform queries, fb n=50M: the cold arm has no warm-up pass and streams a 64 MiB
buffer through cache between repetitions; the warm arm is the identical
configuration with normal warm-up.

| arm | k=1 | k=2 | k=3 | k=4 | k=8 | k=32 | k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| warm, binary/Eytzinger | 0.763 | 0.954 | 1.064 | 1.186 | 1.323 | 1.340 | 1.307 |
| cold, binary/Eytzinger | 0.701 | 0.965 | 1.079 | 1.212 | 1.329 | 1.368 | 1.397 |
| warm, PGM/binary | 1.782 | 1.552 | 1.458 | 1.406 | 1.298 | 1.260 | 1.283 |
| cold, PGM/binary | 1.943 | 1.587 | 1.443 | 1.347 | 1.347 | 1.227 | 1.202 |

Cold shifts Eytzinger's k=1 advantage from 24 to 30 percent and PGM's k=1
advantage from 1.78 to 1.94, and leaves crossover location and the shapes of
both curves unchanged. Three process-cold harness starts after dropping the page
cache give the same picture (binary/Eytzinger 0.752, 0.986, 1.153, 1.223, 1.404,
1.446, 1.472, 1.465 at k = 1, 2, 3, 4, 8, 16, 32, 64). Cold caches do not
change either verdict, so neither the crossover nor the learned-index collapse
is a warm-cache artifact.

### 6.5 Worst-case-gap distribution

`scripts/falsify_gen.py gap` writes 49,611,094 keys in four dense clusters
separated by about 2^62 of empty value space. Queried by rank (`existing`) it
is a rank-uniform control; queried by value (`uniform`) almost every query
lands in an empty gap, so both layouts descend full depth with the answers
concentrated on a few ranks.

| query kind | k=1 | k=2 | k=3 | k=4 | k=8 | k=32 | k=64 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| existing, binary/Eytzinger | 0.772 | 1.034 | 1.168 | 1.249 | 1.415 | 1.473 | 1.471 |
| existing, PGM/binary | 2.334 | 1.929 | 1.714 | 1.706 | 1.562 | 1.475 | 1.484 |
| uniform, binary/Eytzinger | 1.058 | 0.909 | 0.956 | 0.985 | 1.000 | 1.031 | 1.009 |
| uniform, PGM/binary | 0.879 | 0.978 | 0.906 | 0.880 | 0.840 | 0.811 | 0.840 |

Two findings. Rank-uniform queries on this data give the same crossover as
uniform keys, with a *larger* learned advantage at k=1 (2.33 against 1.77 on fb),
which says the clustered values cost binary search more than they cost PGM. And
when the queries fall in the gaps, the entire structure of the result collapses
to a flat tie in which PGM is 16 to 19 percent *slower* than binary at high k:
every query follows the same path, both layouts are hot, and there is no
learned advantage and no layout crossover to measure.

## 7. Oracle

| instrument | queries checked | mismatches |
| --- | --- | --- |
| dedicated oracle window o1, harness, fb n=200M, 1M queries, 3 indexes, 2 kinds, 2 shapes | 12,000,000 | 0 |
| dedicated oracle window o1, kernels `--verify-only`, 1M queries, 4 kernels, 3 ks, 2 kinds | 24,000,000 | 0 |
| dedicated oracle window o1, driver, fb n=200M, 200k queries, 3 indexes, zipf099 | 600,000 | 0 |
| all other receipts in this pass (73 receipts) | 114,040,000 - 36,600,000 = 77,440,000 | 0 |
| **total across 76 receipts** | **114,040,000** | **0** |

Per configuration: every harness receipt checks every query of every
(index, kind) pair before timing, so a five-window full-N receipt checks
20000 x 3 x 2 = 120,000 queries per window and a 1M-query oracle run checks 12M;
the driver checks every query of every repetition, so a 20,000-query, 5-rep,
3-index driver window checks 300,000.

## 8. Window log

Every window below ran under the exclusive lock with governor and EPP at
performance. Time is UTC on 2026-12-23. Loadavg is the 1/5/15 minute triple at
window start and end. `rc` is the wrapper's exit status; `0` means every command
in the window exited 0.

| window | start | end | loadavg before | loadavg after | rc | sha |
| --- | --- | --- | --- | --- | --- | --- |
| w0_validation | 00:37:45 | 00:37:58 | 1.78 1.44 1.39 | 2.02 1.52 1.41 | 0 | 30c2fc1 |
| a1_n50m | 00:38:18 | 00:38:40 | 1.59 1.45 1.39 | 2.15 1.58 1.44 | 0 | 30c2fc1 |
| a2_n50m | 00:38:40 | 00:39:02 | 2.15 1.58 1.44 | 1.76 1.54 1.42 | 0 | 30c2fc1 |
| a3_n50m | 00:39:02 | 00:39:25 | 1.76 1.54 1.42 | 2.29 1.67 1.47 | 0 | 30c2fc1 |
| a4_n50m | 00:39:29 | 00:39:51 | 2.10 1.64 1.46 | 1.86 1.61 1.46 | 0 | 30c2fc1 |
| a5_n50m | 00:39:51 | 00:40:13 | 1.86 1.61 1.46 | 2.36 1.74 1.50 | 0 | 30c2fc1 |
| b1_fulln | 00:40:18 | 00:40:39 | 2.17 1.71 1.49 | 1.99 1.70 1.49 | 0 | 30c2fc1 |
| b2 | 00:40:46 | 00:41:06 | 1.91 1.69 1.49 | 2.17 1.77 1.52 | 0 | 30c2fc1 |
| b3 | 00:41:06 | 00:41:27 | 2.17 1.77 1.52 | 2.12 1.79 1.54 | 0 | 30c2fc1 |
| b4 | 00:41:27 | 00:41:49 | 2.12 1.79 1.54 | 2.79 1.97 1.60 | 0 | 30c2fc1 |
| b5 | 00:41:49 | 00:42:10 | 2.79 1.97 1.60 | 2.57 1.97 1.61 | 0 | 30c2fc1 |
| b6 (osm_cellids) | 00:42:10 | 00:42:31 | 2.57 1.97 1.61 | 2.50 2.00 1.63 | 0 | 30c2fc1 |
| c1 | 00:42:49 | 00:43:40 | 2.01 1.92 1.61 | 2.37 2.03 1.66 | 0 | 30c2fc1 |
| c2 | 00:43:40 | 00:44:28 | 2.37 2.03 1.66 | 2.96 2.25 1.76 | 0 | 30c2fc1 |
| c3 | 00:44:29 | 00:45:17 | 2.96 2.25 1.76 | 2.16 2.15 1.75 | 0 | 30c2fc1 |
| c4 (first attempt) | 00:53:44 | 00:53:55 | 2.05 1.87 1.71 | 3.11 2.05 1.81 | 3 | 30c2fc1 |
| c4 (rerun) | 00:55:35 | 00:56:22 | 0.91 1.58 1.66 | 1.11 1.53 1.64 | 0 | 30c2fc1 |
| c5 (first attempt) | 00:53:59 | 00:54:10 | 3.05 2.02 1.80 | 3.05 2.02 1.80 | 3 | 30c2fc1 |
| c5 (rerun) | 00:56:22 | 00:57:09 | 1.11 1.53 1.64 | 1.22 1.49 1.62 | 0 | 30c2fc1 |
| d1_scaling | 00:46:17 | 00:46:24 | 1.34 1.92 1.70 | 1.39 1.92 1.70 | 0 | 30c2fc1 |
| e1_cold | 00:50:40 | 00:50:56 | 1.71 1.87 1.73 | 1.71 1.87 1.73 | 0 | 30c2fc1 |
| f1 | 00:45:17 | 00:45:45 | 2.16 2.15 1.75 | 1.76 2.06 1.73 | 0 | 30c2fc1 |
| f2 | 00:45:45 | 00:46:14 | 1.76 2.06 1.73 | 1.46 1.95 1.71 | 0 | 30c2fc1 |
| g1_gap | 00:53:29 | 00:53:38 | 1.38 1.66 1.67 | 2.33 1.85 1.74 | 0 | 30c2fc1 |
| h1_thp_always | 00:46:34 | 00:47:37 | 1.34 1.89 1.69 | 1.69 1.88 1.70 | 0 | 30c2fc1 |
| h2_thp_never | 00:47:45 | 00:49:11 | 1.64 1.87 1.70 | 2.12 1.94 1.74 | 0 | 30c2fc1 |
| h3_thp_always2 | 00:49:15 | 00:50:18 | 2.11 1.94 1.74 | 1.87 1.92 1.75 | 0 | 30c2fc1 |
| h4_thp_never2 | 00:57:12 | 00:58:36 | 1.22 1.49 1.62 | 1.33 1.46 1.60 | 0 | 30c2fc1 |
| h5_thp_always3 | 00:58:53 | 00:59:55 | 1.18 1.41 1.58 | 1.29 1.42 1.57 | 0 | 30c2fc1 |
| o1_oracle | 00:51:01 | 00:52:17 | 1.66 1.85 1.73 | 1.67 1.77 1.71 | 0 | 30c2fc1 |
| b5 clean rerun | 01:00:05 | 01:00:22 | 1.21 1.44 1.55 | 1.36 1.46 1.54 | 0 | 30c2fc1 |

The two `rc=3` windows are the harness refusing to time because the external
1-minute load average exceeded 2.0 after a burst of back-to-back windows (the
receipt's `invalid_reason` is "external loadavg_1m 2.11 (raw 3.11) > 2 at
after"). Both were rerun in a quiet window; no receipt from those attempts is
used. Two further receipts were replaced for the same reason: the original b5
window had 12 groups flagged `noisy` (IQR above 25 percent) and was rerun, and
an earlier c4/c5 pair was rerun as above.

## 9. What I could not test

* **Query skew through the committed CLI.** It has no distribution switch, so
  Zipfian and hot-set arms run in `scripts/falsify_skew.cpp`, which reuses the
  committed steppers but not the committed driver loop. Validated against the
  harness (section 2) to within 2 to 9 percent on the same window, so it cannot
  hide an effect larger than that, but it is a second implementation.
* **A fully cold working set.** The cold arm flushes the LLC with a 64 MiB
  stream and uses process-cold starts after a page-cache drop, but the 400 MB
  key array cannot be evicted from DRAM and re-faulted per trial without
  `mlock`/`mmap` gymnastics that would change the page layout being measured.
  So "cold LLC" is tested; "cold DRAM" is not.
* **books and wiki_ts at n=200M.** Time. C1's full-N half is a claim about fb
  and osm_cellids, and those two are covered (5 windows and 1 window).
* **rmi and tlx under the same attack.** Both were excluded to keep the window
  budget.  C1 to C4 do not involve them, but Track A's wider ranking
  claims would need the same treatment.
* **Randomized k order per repetition.** The harness loops k contiguously
  inside an index and a repetition, so I use one fixed shuffled order plus
  reversed index order across windows. A driver that re-randomizes the k order
  per repetition would close this gap; the effect size it could hide is bounded
  by the 1 to 2 percent per-k IQR I measure across windows.
* **Hardware counters beyond DTLB misses.** `cycles:u` reports `unavailable`
  in my perf pairs on this kernel, `ls_dmnd_fills_from_sys.ext_cache_local`
  subtracts to zero, and uncore `amd_l3` is blocked, so DRAM fill counts,
  L2 miss rates and cycles per query cannot corroborate anything here. Only
  `instructions` and `ls_l1_d_tlb_miss.all` came back usable.
* **The 20.7 / 4.5 DTLB numbers as stated.** Not reproducible at any page
  configuration I tried (section 6.2). Either they were computed with a
  different denominator than the per-query one I used, or they came from a
  configuration I did not reconstruct. I report the ratio they match and the
  absolute values they do not.

## 10. Summary for the paper

If Track A and Track B want to keep their numbers, three sentences need
changing. "k*=3 on all four datasets" should become "k*=3 on all four datasets
under rank-uniform queries at n=50M; the crossover moves to k=2 or disappears
entirely under skewed or hot-set workloads". "Because Eytzinger takes about
20.7 L1-DTLB misses per query against binary's 4.5" should become "page-walk
pressure contributes about a third of the late-k gap (1.43x with 2MB pages
against 1.56x with 4KB pages) but is neither necessary nor sufficient for the
crossover: the layout with more page walks under 4KB pages is the one that
wins". "Eytzinger's concurrency gain is exactly zero" should become "about 15
percent at full N (1.35 to 1.56 M queries per second), against 2.6x for binary".

Everything else I attacked held: the crossover exists and never reverses, the
learned advantage collapses at full N to 1.03x, and the co-design with eps=256
brings the learned config level with group-prefetched binary at k=32.
