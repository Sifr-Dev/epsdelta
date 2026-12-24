# epsdelta frontier: final report

Branch `frontier/mlp-codesign`, base `951c1c4` (phase2-release, never modified). Data: SOSD
200M uint64 keys, md5-verified, prefixes bounded by `--n`. Host: mobilis, AMD Ryzen 7
7435HS, 16 hardware threads. Every number below is a receipt in
`artifacts/proofs/frontier/`; the receipt path and the git SHA that produced it are in
section 3b.

## 1. Executive verdict

No track reached a publishable breakthrough as the mission defined it. The co-designed learned lookup does not dominate binary search across both regimes at full scale, and the learned-versus-comparison reversal does not reproduce as a rank flip at any concurrency depth. What the branch does contain is a defensible systems result of a different shape: a reproducible, model-predicted layout crossover at k* = 2 to 3 whose cause is only partly translation; a measured account of where learned-index time actually goes, namely a memory-bound model stage that no amount of last-mile co-design can hide; the demonstration that the paper's learned advantage at high concurrency is a 50M-key artifact that evaporates at 200M keys; and a workload-dependence result in which the same learned lead runs from 1.79x under uniform traffic to a 16 to 19 percent loss under worst-case gaps. Three hypotheses were falsified with receipts, four kernels were killed with counter evidence, and one execution-layer improvement survived. The recommendation is therefore not a headline rewrite but an added results section plus a demotion of the current reversal claim to a workload-qualified and scale-qualified statement.

### What to do next

Add one results section, do not rewrite the paper. It has four parts, each of which this
branch can support today with numbers and a receipt: (1) the protocol correction, that the
paper's batch loop is not a concurrency knob, since explicit k-way concurrency buys 2.3x for
binary search but only 1.0 to 1.2x for the same Eytzinger structure that the batch protocol
ranks first; (2) the layout crossover at k* = 2 to 3 with its measured mechanism and its
workload dependence; (3) the scale result, that PGM's lead over binary search on
`fb` falls from 1.77x at k=1 to 1.32x at k=32 at 50M keys and from 1.63x to 1.05x at 200M
keys, so the paper's high-concurrency learned advantage is a 50M artifact; (4) the
attribution, that the learned model stage costs 86.7 ns per query and is memory bound, which
is why execution-layer co-design cannot break the reversal. Then qualify every sentence that
presents the batch reversal as a property of the indexes rather than of the protocol, and
replace the causal noun in the tail-latency reversal sentence, which today attributes the
reordering to cross-query overlap by inference rather than by measurement. The concrete edits,
anchored to section labels and line-level wording, are in `docs/paper_upgrade_plan.md`. The
one experiment worth funding next is a model stage whose dependent path is cache resident:
that is the only term the attribution leaves, and it is a model-side change, not a
last-mile one (`docs/cascade_memo.md`, item iii).

## 2. Track verdicts

### Track A: the concurrency curve and a predictive T(k)

Verdict: systems upgrade plus a clean negative on the stated hypothesis.

- **The crossover survives.** Plain binary search overtakes Eytzinger at k* = 3 on all four
  datasets at n=50M, bootstrap 95 percent CI [3,3] on `books`, `fb`, `osm_cellids` and [2,3]
  on `wiki_ts`, p(cross)=1.00 over 500 resamples. Eytzinger carries 1.31 to 1.37 times
  binary search's throughput at k=1 and binary search carries 1.38 to 1.42 times Eytzinger's
  at k=64. The falsification pass found the same ordering
  in 20 of 20 dataset-windows, all crossing between k=2 and k=3 (median binary/Eytzinger
  ratio 0.98 at k=2 and 1.14 at k=3 on `fb`).
- **The learned flip is falsified.** PGM is first at every k on every dataset; no
  learned-versus-comparison rank flip appears in either direction. On `fb` at 50M the
  PGM/binary ratio falls 1.768 (k=1) to 1.324 (k=32) to 1.289 (k=64) and never crosses 1.
  At full N it falls 1.631 to 1.045 to 1.031, which is inside this host's noise floor.
- **The model meets its bar on real data and fails where the gap is inside noise.** The
  structural roofline (three global constants CPI, L_txn, q; every other input measured)
  predicts T(k) out of sample with mean absolute relative error 11.5 percent (`books`),
  8.4 (`fb`), 9.8 (`osm_cellids`), 11.2 (`wiki_ts`) against a 15 percent bar, picks the
  binary-versus-Eytzinger winner 43 of 44 times at k>=2 against 4 of 44 for the trivial
  "k=1 winner stays winner" rule, orders pairs 276 of 288 (95.8 percent) against 219 of 288
  (76.0 percent), and locates k* within one grid step on all four datasets (predicted
  2.33 / 2.10 / 2.00 / 3.42 against measured 3). The two pre-registered forms failed
  (16.0 to 27.9 percent mean error, 56.9 to 86.1 percent pairwise) and are reported as the
  negative for the hypothesis as stated.
  - **Honest caveat, load bearing.** The quadrature exponent q was selected among
    {0, 2, 2.5, 3} on the real-data holdout errors before the synthetic evaluation, so q is
    not an out-of-sample quantity; the three constants were refit per holdout and frozen,
    which is. The model also fails on pairs whose gap is inside the host noise (binary
    against RMI on synthetic data, 43.8 percent) and mis-prices RMI at `osm_cellids` by
    about 30 percent because it prices dependent window probes by instruction count.

### Track B: execution-layer co-design of the learned last mile

Verdict: hypothesis falsified in the batched regime at full file size, supported in the
serialized regime. Four variants, each with its decisive number at `fb`:

| variant | verdict | decisive number |
| --- | --- | --- |
| B1 AVX2 branchless last mile | partially dominates | 2876 q/ms at eps=64 against 1382 for the batch `std::lower_bound` path (2.08x) at k=1, exact on every query; flat in k (2264 to 2330 from k=1 to k=32), so group-prefetched round-robin binary overtakes it from k=8 |
| B2 whole-window group prefetch | killed | at `fb` eps=256 k=32 the phased kernel is 2544 q/ms against 5390 for the round-robin engine, and its own no-prefetch twin (2691) beats it; the prefetch phase alone costs 137.1 ns/query |
| B3 line-aware epsilon | partially dominates | eps=256 keeps 1.21x against group-prefetched binary at k=32 at 50M (1.15x in the three-window replication) where eps=64 has fallen to 1.05x, at 0.23x the index bytes; at full N it narrows the loss from 0.902 to 0.974 without reversing it |
| B4 model-stage pipelining | killed | 0.93 to 1.06 of the phased kernel's throughput, slower at every k>=4 in all four receipts (worst 0.931) with an identical model phase (91.1 against 91.0 ns at k=32): the model stage is resource bound, not order bound |
| RMI root model plus packed first keys | works, and is moot | model stage 166 to 118 ns for +10.8 percent index bytes, but RMI's windows are 114 cache lines per query at B=16384 against PGM's 17, so RMI loses to PGM before the root counts |

The load-bearing table, `fb` at the full 200M keys, paired per-repetition ratio of the
co-designed learned path (`pgm.bin.pf`) against group-prefetched binary (`binary.pf`):

| eps | k=1 | k=8 | k=32 | k=64 |
| --- | --- | --- | --- | --- |
| 256 (chosen) | 1.554 | 1.088 | 0.974 | 1.007 |
| 64 (published) | 1.863 | 1.047 | 0.902 | 0.881 |

Epsilon is the lever: eps=256 against eps=64 is +16 points of paired throughput at k=32
at 50M keys, and it uses 0.23x the index bytes (0.00965 against 0.04253 bytes per key).
Co-design converts a 10 percent loss into a level result; it does not break the reversal.

### Phase 1: the measurement instrument

Verdict: built, validated, and it is the most reusable artifact in the branch.

- Four shapes share one dispatch: `batch` (the paper's protocol), `serialized` (one
  dependent probe per lane per round), `pipelined` (same, plus a prefetch of each lane's
  next probe), `two-stage` (model stage for all lanes, then windows). TLX exposes no
  inspectable state and is `batch` only; PGM's stage 1 is one opaque call, so PGM
  `two-stage` equals `serialized` by construction, recorded rather than hidden.
- Counters available at `perf_event_paranoid=1` on this host: `cycles`, `cycles:u`,
  `instructions`, `cache-references`, `cache-misses`, `branch-misses`,
  `stalled-cycles-frontend`, `ls_not_halted_cyc`, `ls_dispatch.ld_dispatch`,
  `ls_mab_alloc.all_allocations`, `ls_alloc_mab_count`, `ls_inef_sw_pref.mab_mch_cnt`,
  `l2_cache_misses_from_dc_misses`, `l2_cache_req_stat.ls_rd_blk_c`,
  `ls_dmnd_fills_from_sys.ext_cache_local`, `ls_dmnd_fills_from_sys.mem_io_local`,
  `ls_any_fills_from_sys.int_cache`, `ls_l1_d_tlb_miss.all`, `l2_latency.l2_cycles_waiting_on_fills`,
  `ex_ret_brn_misp`, `ex_ret_instr`, `ic_fw32`, and the walk counters `tlb_reload_*_l2_miss`
  used by the cause thread.
- Unavailable, verbatim: `LLC-loads` `<not supported>`, `LLC-load-misses`
  `<not supported>`, `mem_load_retired.l3_miss` `<not supported>`,
  `stalled-cycles-backend` `<not supported>`, `de_no_dispatch_per_system_control`
  `Bad event name`. Uncore `amd_l3` is not exposed at paranoid=1. A hard ceiling of five
  events per `perf stat` group was found by probing: a sixth event makes perf print
  `<not counted>` for the whole group at 0.00 percent enabled with no diagnostic.
- Which counters the branch actually trusts: `instructions` (a count, stable), the
  `ls_l1_d_tlb_miss.all` and `tlb_reload_*_l2_miss` pair (after the denominator fix in
  section 3a), and the walk-clock wall times. `cycles:u` came back `unavailable` in the
  falsification thread's perf pairs and disagreed with wall clock by about 2.4x in one
  Track B group, so no claim rests on a cycles-per-query ratio alone.

### Phase 3: adversarial falsification and cause resolution

| claim | verdict | the number that decides it |
| --- | --- | --- |
| C1: binary overtakes Eytzinger at k*=3 (50M) and k*=2 (full N) | survives in the ordering, weakened in the constants | 20 of 20 dataset-windows cross between k=2 and k=3 at 50M (0.98 at k=2, 1.14 at k=3 on `fb`); full N crosses at k=2 in 4 of 5 `fb` windows (median 1.074), and every window has binary ahead by at least 11 percent at k=3. But k* moves to 2 under Zipf s=0.99, to k=1 under a spread 1 percent hot set, and there is no crossover at n<=1M |
| C2: the learned advantage collapses at full N | survives | 5 windows on `fb` at 200M: PGM/binary 1.675 at k=1 falling monotonically to 1.031 at k=64, window range 0.985 to 1.068, one window with binary ahead |
| C3: eps=256 is level with group-prefetched binary at k=32 at full N | survives, as a tie | 10 receipts over 5 windows: 1.023 at eps=256 (1.003 to 1.031), 0.904 at eps=64 (0.899 to 0.915) as the falsification analysis reports them; pooling the same ten receipts by hand gives 1.02 (1.00 to 1.05) and 0.92 (0.87 to 0.94), the same verdict. The narrowing is +12 points, larger than the +7 claimed |
| C4: the crossover is caused by page/TLB locality, not chain depth | half survives, half refuted | chain depth is exactly equal (25.66 probes/query at 50M, 27.66 at 200M) and the causal half fails: under 2MB pages binary still wins 1.43x at k=8 (1.56x with 4KB), and under 4KB pages the layout with more walks per query is binary (7.40 against 5.26) and it is the one that wins. Page walks are about a third of the late-k gap and are neither necessary nor sufficient |
| DTLB denominator disagreement (20.7/4.5 against 4.15/0.93) | resolved: one divisor bug | the falsifier's absolute figures are the same per-iteration count divided again by `iters`; reconstructed from its own receipt, 415450.4/20000 = 20.77 (Track A) and 415450.4/100000 = 4.15 (theirs), with an A/B ratio of exactly 150.0 in all six cells. Track A was right |
| late-k gap attribution at k=32 | measured, mostly unexplained | gap is 289.9 cycles (1.29x) at 50M and 589.4 (1.48x) at full N; branch mispredicts 8.7 / 4.9 percent, L1 DTLB misses served by the L2 TLB 27.3 / 15.1 percent, true page walks 0.1 / 2.0 percent, unexplained 63.9 / 78.0 percent |
| THP natural experiment | confirms the falsifier | going from 4K to 2M pages cuts true walks per query by more than 300x (26.9 to 0.003) while k* moves one grid step (3 to 4) and the k=32 ratio moves 0.02 (1.293 to 1.270). Ordering does not track translation |

Incidental findings of the branch, each with a receipt: the worst-case-gap workload queried
in value space collapses the whole structure to a flat tie in which PGM is 16 to 19 percent
slower than binary at high k; a spread hot set halves PGM's k=1 lead at 50M (1.79 to 1.14);
cold caches change neither verdict; and Track A's "Eytzinger concurrency gain is exactly
zero" at full N is really about 15 percent (1.36 to 1.56 M queries per second).

## 3. Summary tables

### 3a. Claims and verdicts

| claim | verdict | disposition |
| --- | --- | --- |
| A learned index wins at high concurrency because its dependent chain is short while its compute is hideable | falsified | PGM leads at every k; no rank flip at any depth |
| The paper's batch reversal is a property of the indexes | refuted as stated | it is a property of the loop shape; under explicit concurrency the ranking does not reverse |
| Binary overtakes Eytzinger at finite k | established | k* = 3 at 50M (all four datasets), k* = 2 at full N (4 of 5 windows), workload and size qualified |
| The cause is page-walk cost | refuted | translation is a quarter to a third of the late-k gap; walks are under 2 percent of it |
| A closed-form T(k) from measured structure predicts the curve | established with a stated caveat | 8.4 to 11.5 percent out of sample against a 15 percent bar; exponent q chosen on real-data holdout |
| Execution-layer co-design breaks the reversal at full N | falsified | 0.974 at eps=256 and 0.902 at eps=64 at k=32, 200M keys |
| Epsilon tuned for lines dominates the published epsilon | established | +16 points at k=32 at 0.23x the index bytes |
| The learned model stage is memory bound and dominates | established | 86.7 ns/query, flat in k, scaling with segment table size, 27.7 ns with no dependent load |
| The learned advantage is a 50M artifact | established | 1.77x at k=1 (50M) against 1.63x (200M); 1.32x at k=32 (50M) against 1.05x (200M) |
| Learned wins are workload independent | refuted | uniform 1.79x, spread hot set 1.14x, worst-case gaps 16 to 19 percent slower, all at 50M |
| Eytzinger's full-N concurrency gain is exactly zero | corrected | about 15 percent (1.36 to 1.56 M q/s), against 2.6x for binary |

### 3b. Headline numbers, with receipt and producing SHA

SHA is the `metadata.git_sha` inside the receipt, abbreviated. `ec1c018` is a pre-rebase
branch state of the Track B kernels commit (child of `6c131fa`); the same content is on the
deliverable branch as `25d2af1`. All paths are relative to `artifacts/proofs/frontier/`.

| number | value | receipt | SHA |
| --- | --- | --- | --- |
| crossover k* (binary over Eytzinger, 50M, four datasets) | 3, CI [3,3]/[2,3], p=1.00 | `trackA/sweep_{books,fb,osm_cellids,wiki_ts}_n50m.json`, derived in `results/frontier/trackA/crossover.json` | 6c131fa |
| eytzinger k=1 lead / k=64 deficit | 0.741 to 0.765 / 1.378 to 1.419 | same four receipts | 6c131fa |
| PGM/binary, `fb`, 50M, k=1/32/64 | 1.768 / 1.324 / 1.289 | `trackA/sweep_fb_n50m.json` | 6c131fa |
| PGM/binary, `fb`, full N, k=1/32/64 | 1.631 / 1.045 / 1.031 | `trackA/sweep_fb_nfull.json` | 31187d7 |
| crossover k* at full N | 2 (4 of 5 windows), median ratio 1.074 | `falsify/b{1..5}_fb_nfull.json`, `falsify/analysis/C1_bin_over_eytz_fb_nfull_clean.json` | 30c2fc1 |
| PGM/binary full N, 5-window median | 1.675 (k=1) to 1.031 (k=64) | `falsify/analysis/C2_pgm_over_bin_fb_nfull_clean.json` | 30c2fc1 |
| model holdout error, four datasets | 11.5 / 8.4 / 9.8 / 11.2 percent mean abs rel | `results/frontier/trackA/model_fit.txt` | c18e132 |
| model winner task (binary vs eytzinger, k>=2) | 43/44 = 97.7 percent vs 4/44 = 9.1 | same | c18e132 |
| model predicted k* | 2.33 / 2.10 / 2.00 / 3.42 against measured 3 | same | c18e132 |
| synthetic falsification | 8.0 percent mean error, 90.6 percent pooled ordering, 43.8 percent on binary vs rmi | `results/frontier/trackA/synthetic_eval.txt` | c18e132 |
| co-designed learned vs binary.pf, full N, eps=256 | 1.554 / 1.088 / 0.974 / 1.007 | `trackB/sweep_fb_fullN.json` | ec1c018 |
| same at eps=64 | 1.863 / 1.047 / 0.902 / 0.881 | `trackB/sweep_fb_fullN_eps64.json` | ec1c018 |
| eps=256 vs binary.pf, 50M, three windows, k=32 | 1.150 / 1.140 / 1.181 (median 1.150) | `trackB/replicate_fb_eps256_rep{1,2,3}.json` | ec1c018 |
| eps=256 vs eps=64 at k=32, 50M | 1.207 against 1.049 | `trackB/headline_fb_eps256.json`, `trackB/headline_fb_eps64.json` | ec1c018 |
| index bytes per key, eps=256 against eps=64 | 0.00965 against 0.04253 (0.23x) | `trackB/space_fb_n50m.json` | ec1c018 |
| model stage PGM, 50M, k=1/8/32 | 86.7 / 78.7 / 77.0 ns | `trackB/modelprobe_fb_n50m.json` | ec1c018 |
| model stage PGM against n | 59.8 (5M), 79.3 (25M), 86.7 (50M), 96.5 (100M) ns | `trackB/modelprobe_fb_n{5000000,25000000,n50m,100000000}.json` | ec1c018 |
| no-dependent-load control | 27.7 ns (k=1) | `trackB/modelprobe_fb_n50m.json` | ec1c018 |
| B2 prefetch phase cost at k=32, eps=256 | 137.1 ns/query, against 0.4 for its no-prefetch twin | `trackB/b4_fb_eps256.json` | ec1c018 |
| B2 and B4 throughput against the round-robin engine at k=32, eps=256, `fb` | 2544 and 2418 q/ms against 5390 | `trackB/b4_fb_eps256.json`, `trackB/headline_fb_eps256.json` | ec1c018 |
| C1 20/20 windows | 0.98 at k=2, 1.14 at k=3 median | `falsify/analysis/C1_bin_over_eytz_fb_n50m.json` and the four dataset files | 30c2fc1 |
| C3 full-N k=32 | 1.023 (eps=256), 0.904 (eps=64) | `falsify/c{1..5}_fb_fulln_eps{256,64}_r{1,2}.json` | 30c2fc1 |
| worst-case gaps, PGM/binary | 0.811 at k=32 (18.9 percent slower), 0.840 at k=64 | `falsify/g1_gap_n50m.json` | 30c2fc1 |
| uniform against hot set, PGM/binary at k=1 | 1.798 against 1.138 | `falsify/f{1,2}_fb_n50m_{uniform,hot1spread}.json` | 30c2fc1 |
| chain depth | 25.66 (50M), 27.66 (200M) probes/query, both layouts | `cause/summary.json`, `falsify/a*.json` | ea60068 / 30c2fc1 |
| DTLB per query, Eytzinger against binary at k=1 | 21.07 against 4.79 | `cause/counters_50m.json` | ea60068 |
| true page walks per query | 0.156 against 0.064 (2.3 percent of the misses) | same | ea60068 |
| k=32 gap decomposition | 289.9 cycles at 50M, 589.4 at full N, unexplained 63.9 / 78.0 percent | `cause/summary.json` | ea60068 |
| THP arms | k*=3 (4K) against k*=4 (2M), walks 26.9 against 0.003 | `cause/thp_s1_{off,on}.json`, `cause/counters_50m_{4k,2m}.json` | ea60068 |
| noise floor, identical batch code | 1.2 to 3.4 percent (comparison), 9.9 to 40.2 percent (learned) | `trackA/sweep_*_n50m.json` batch rows | 6c131fa |

### 3c. Host conditions and measured repeatability floors

| item | value | source |
| --- | --- | --- |
| CPU | AMD Ryzen 7 7435HS, 8 cores, 16 hardware threads, AVX2, no AVX-512 | `artifacts/proofs/machine_info.txt`, receipts (`nproc` 16) |
| caches and memory, measured by pointer chase | L1 1.30 ns, L2 4.64 ns (256 KiB), L3 15.07 to 15.23 ns (1 to 4 MiB), DRAM 84 to 96 ns (32 to 512 MiB) | `memory_probe.json` |
| RAM | 15 GB; peak observed in the branch 7.0 GB (full-N `fb` with PGM and Eytzinger built together) | falsification report, window logs |
| governor and EPP | `powersave` / `power` at rest; `performance` / `performance` inside every window, restored by an EXIT/INT/TERM trap | per-window receipts: Track A 10/10 `performance` before and after (EPP recorded before only in that schema), Track B 10/10, falsify 9/9, cause 2/2 (`cause/windows/*.json`) |
| core clock during windows | min 411 MHz, max 3.06 GHz, per-CPU `scaling_cur_freq` recorded before and after | `trackA/sweep_fb_n50m.json` metadata |
| TSC | calibrated per invocation, 3.0941 to 3.0943 GHz across every receipt | all receipts (`tsc_ghz`) |
| pinning | `taskset -c 2`, single thread; SMT sibling cpu3 measured 0.2 to 4.1 percent busy | `cause/summary.json`, window receipts |
| quiet-host gate | external 1-min loadavg <= 2.0 after subtracting this process's own thread contribution, and no foreign process above 15 percent CPU; both recorded | `docs/frontier_harness.md`, every receipt |
| repeatability floor, identical code | 1.2 to 3.4 percent for comparison indexes; 9.9 to 40.2 percent for learned indexes across one window | `trackA/sweep_*` batch rows |
| repeatability floor, across windows | learned-index window to window 10 to 40 percent; ratio spread 3 to 4 percent for a replicated paired claim | Track B three-window replication |
| decision rule | a learned-index difference under about 8 percent is a tie; a win needs three independent windows | CREW.md, learned from Track A |

### 3d. Oracle accounting

Every timed query is compared against `std::lower_bound` on the deduped array before timing
counts. Mismatches are zero everywhere. Counts below are the sums recorded in receipt
metadata; the `count` field is per (index, kind) pass.

| thread | queries verified | receipts | path |
| --- | --- | --- | --- |
| Phase 1 harness probes | 1,800,000 | 2 | `probe_{books,fb}_n20m.json` |
| Track A | 4,000,000 | 15 (2 of them the superseded `suspect_*` pair, 720,000 of the total) | `trackA/*.json` |
| Track B | 143,360,000 | 22 | `trackB/*.json` |
| Phase 3 falsification | 79,440,000 recorded in metadata, 114,040,000 by the thread's own accounting (which includes driver-side per-repetition checks) | 61 harness receipts, 29 windows, plus 24,000,000 from a verify-only window and 12,000,000 from a dedicated 1M-query harness window | `falsify/*.json`, `falsify/o1_oracle_{harness,kernels}_fb_nfull.json` |
| Cause resolution | 306,000,000 | 4 counter receipts | `cause/counters_{50m,50m_4k,50m_2m,fulln}.json` |
| **total** | **534,600,000 recorded (569,200,000 including the falsifier's driver-side checks)** | 109 receipts | zero mismatches |

Two Track B receipts carry `valid: false` with zero checks: the quiet-host gate refusing to
time when a foreign process was above 15 percent CPU. They contain no timing data and are
not quoted.

## 4. The scale table

Learned (PGM, published eps=64) against binary search, serialized shape, existing keys,
`fb`. Track A columns are single-window harness receipts (the same code at both sizes);
the falsification columns are medians over five windows.

| quantity | 50M keys | full 200M keys | source |
| --- | --- | --- | --- |
| PGM/binary, k=1 | 1.768 | 1.631 | `trackA/sweep_fb_n{50m,nfull}.json` |
| PGM/binary, k=32 | 1.324 | 1.045 | same |
| PGM/binary, k=64 | 1.289 | 1.031 | same |
| PGM/binary, k=1 (5 windows) | 1.798 (driver, uniform) | 1.675 | `falsify/f1_fb_n50m_uniform.json`, `falsify/analysis/C2_pgm_over_bin_fb_nfull_clean.json` |
| PGM/binary, k=32 (5 windows) | 1.239 (driver, uniform) | 1.089 | same |
| binary/Eytzinger crossover k* | 3 (20 of 20 windows) | 2 (4 of 5 windows; every window ahead by k=3) | `falsify/analysis/C1_*` |
| Eytzinger gain, k=1 to k=64 | 1.19 to 1.23x | 1.36 to 1.56 M q/s (+15 percent) | `falsify/b{1..5}_fb_nfull.json` |
| binary gain, k=1 to k=64 | 2.25 to 2.31x | 1.05 to 2.73 M q/s (2.6x) | same |
| co-designed learned (eps=256) against binary.pf at k=32 | 1.207 | 0.974 (Track B), 1.023 (5-window median) | `trackB/headline_fb_eps256.json`, `trackB/sweep_fb_fullN.json`, `falsify/c*_fb_fulln_eps256_*` |

Reading: at 50M keys the learned index keeps a lead at every concurrency depth, from 1.77 to
1.29. At 200M keys the lead is 1.63 at k=1 and 1.05 at k=32, and no measurement in this
branch separates it from a tie at k>=32 (one of five windows puts binary ahead at k=64). The
layout crossover moves from k=3 to k=2 and becomes larger, which is the opposite direction
from the learned lead: the effect that grows with size is the comparison-index layout effect,
not the learned one.

## 5. Measurement methodology and its limits

### 5a. Shapes

`batch` is a plain for-loop with a timer pair per call: the paper's protocol, and the
reference for every ratio. `serialized` is an explicit k-lane state machine that advances
each lane by exactly one dependent memory probe per round, so in-flight parallelism is set
by the harness. `pipelined` adds a software prefetch of each lane's next probe. `two-stage`
runs the model stage for all lanes and then the windows. Per-lane latency includes the wait
for the other k-1 lanes, so throughput is the quantity compared across k; per-lane latency
is what a latency-target system would feel.

### 5b. Order discipline

Track A swept k ascending inside an index; that is a fixed-order threat and is flagged as
such. The falsification pass swept a fixed shuffled order `1,64,2,32,3,16,4,8` in every
window and reversed the index order in alternate windows. Track B made repetitions the outer
loop and rotated the kernel order by `rep * (n_kernels / reps)`. Comparisons are always
paired inside a repetition, inside one window: the ratio of two throughputs measured within
a few hundred milliseconds of each other. No cross-window ratio is quoted as a paired
result.

### 5c. The quiet-host gate and what it cannot catch

The gate refuses to time when the external 1-min load average exceeds 2.0 (raw load minus
this process's own busy thread) or when any foreign process is above 15 percent CPU; drift
of the idle pointer-chase floor beyond 2x sets a soft invalid flag. It caught real
contamination three times (two falsification windows, one Track B window) and those windows
were rerun.

What it cannot catch: (i) a sum of sub-15-percent consumers, which is the normal state of
this desktop (browser renderer, compositor, editor); (ii) activity on the SMT sibling
thread, measured at 0.2 to 4.1 percent and therefore priced into the noise floor rather than
excluded; (iii) monotone drift inside a window below the per-k IQR, which is why the
repeatability floor is measured from identical batch rows rather than assumed; (iv) CPU use
by another thread of this crew that never holds the flock, which is exactly what happened
(section 5d, incident 1); (v) DRAM residency, which no flush can evict for a 400 MB array.

### 5d. Counted incidents

1. **One thread ran outside the flock.** Track A ran five CPU-heavy steps outside the
   measurement lock (synthetic generation, the crossover bootstrap, matplotlib rendering,
   the model fits), and a 7 s plot render fell inside its own full-N window
   (00:13:55 to 00:16:36). Those two receipts are renamed `suspect_*`, are used nowhere, and
   were rerun; the measured effect is at most 4 percent (fb binary k=64 gain 2.59 clean
   against 2.52 suspect). Track B's gate independently refused two windows during the same
   period. Cost is Track A's; the lesson is in CREW.md.
2. **One thread deadlocked its own wrapper.** Track B wrapped `scripts/frontier_run.sh` in
   an outer `flock` on the same lock file, which the wrapper takes itself; the window hung
   until the inner wait timed out. About 20 minutes lost, no receipt affected.
3. **One sysctl write silently did not take.** The cause thread's page-size arms were meant
   to run under `transparent_hugepage=madvise`, but the `sudo tee` of the sysfs knob did not
   take inside the window, so both arms ran under `always`. The per-process
   `MADV_HUGEPAGE` still decided the arm, which the DTLB and walk counters prove
   (26.9 walks per query in the 4K arm against 0.003 in the 2M arm), so the natural
   experiment stands, and the receipts record the mismatch rather than hiding it.

### 5e. What remains untested

- Cold DRAM. Cold LLC is tested (64 MiB flush between trials plus process-cold starts after
  a page-cache drop); a fully cold working set is not, and cannot be without changing the
  page layout being measured.
- Randomized k order per repetition. The falsification pass randomizes once per branch, not
  per repetition; the effect it could hide is bounded by the 1 to 2 percent per-k IQR.
- `books` and `wiki_ts` at full N. The scale claim is about `fb` and `osm_cellids`.
- RMI and TLX under the same adversarial attack. Both were excluded to keep the window
  budget; Track A's wider ranking claims about them are un-attacked.
- A three-level page-size ladder (4K, 2M, 1G). The 4K against 2M arm already fails the
  monotone-k* test, which is why no causal translation claim is made.
- PGM's stage 1 decomposed. The wrapper offers one opaque `search()` call, so PGM
  `two-stage` is `serialized`; a level-split PGM stage is the next experiment, not a
  measurement this branch has.
- A cache-resident model path, eps=1024, and any non-x86 host.
- Per-window command logs are gitignored by the repository (`*.log` with narrow
  exceptions). The JSON receipts and window receipts are tracked and are what the numbers
  come from; the verbatim `tb_*.log`, `falsify/windows/*.log` and `cause/windows/*.log`
  files exist only in the producing worktrees.

## 6. Reproduction

Build (this is the only step that needs network on a fresh checkout, for the pinned PGM and
TLX sources; both are copied into `build/_deps/` as the top-level CMake already does):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8 --target epsdelta_frontier epsdelta_frontier_selftest \
    epsdelta_frontier_kernels epsdelta_frontier_kernel_selftest
ctest --test-dir build -R frontier
```

Every timed command runs through a window wrapper that takes the exclusive flock, raises
governor and EPP to `performance`, pins to cpu 2 and restores from a trap. Harness sweep:

```bash
scripts/frontier_run.sh ./build/epsdelta_frontier \
  --files /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin --n 200000000 \
  --indexes binary,eytzinger,tlx,pgm,rmi --k 1,2,3,4,6,8,12,16,24,32,48,64 \
  --shapes batch,serialized,pipelined,two-stage --kinds existing,missing \
  --queries 20000 --reps 5 --warmup 1 --seed 42 --pin-core 2 \
  --out artifacts/proofs/frontier/trackA/sweep_fb_nfull.json
```

Track A's model, crossover, synthetic falsification and figures (they read the committed
receipts, they do not re-measure):

```bash
python3 scripts/frontier_model.py model
python3 scripts/frontier_model.py crossover --boot 500
python3 scripts/frontier_model.py synth_eval
python3 scripts/frontier_model.py plot
```

Track B's kernels, the attribution, the epsilon sweep and the oracle gate:

```bash
scripts/frontier_run.sh ./build/epsdelta_frontier_kernels --list-kernels
scripts/frontier_run.sh ./build/epsdelta_frontier_kernels \
  --files /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin --n 200000000 \
  --kernels binary.pf,pgm.bin.pf,pgm.simd,pgm.pipe --k 1,8,32,64 \
  --kinds existing,missing --queries 20000 --reps 5 --seed 42 --pgm-eps 256 \
  --pin-core 2 --out artifacts/proofs/frontier/trackB/sweep_fb_fullN.json
scripts/frontier_run.sh ./build/epsdelta_frontier_kernels \
  --files /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin --n 50000000 \
  --model-probe --pin-core 2 --out artifacts/proofs/frontier/trackB/modelprobe_fb_n50m.json
scripts/frontier_run.sh ./build/epsdelta_frontier_kernels \
  --files /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin --n 200000000 \
  --verify-only --verify-queries 1000000 --pin-core 2 \
  --out artifacts/proofs/frontier/trackB/verify_fb_nfull.json
```

The falsification suite (one window per name, commands on stdin, window receipts written by
the wrapper):

```bash
scripts/falsify_window.sh a1_n50m <<'EOF'
./build/epsdelta_frontier --files /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin \
  --n 50000000 --indexes binary,eytzinger,pgm --k 1,64,2,32,3,16,4,8 \
  --shapes batch,serialized --kinds existing --queries 20000 --reps 5 --seed 42 \
  --pin-core 2 --out artifacts/proofs/frontier/falsify/a1_fb_n50m.json
EOF
./build/epsdelta_frontier_kernels --help          # skew driver usage
scripts/falsify_gen.py gap --n 50000000 --seed 20261223 --out /tmp/gap_50m.bin
scripts/cause_window.sh c1_50m <<'EOF'
python3 scripts/cause_perf.py --file /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin \
  --n 50000000 --label 50M --ks 1 8 32 --groups core walk fill --queries 20000 \
  --iters 150 --reps 3 --arm thp_always \
  --out artifacts/proofs/frontier/cause/counters_50m.json
EOF
python3 scripts/falsify_analyze.py
python3 scripts/cause_analyze.py
```

No single one-command entry point exists for the frontier chain: `scripts/reproduce.sh`
regenerates the paper's own artifacts and is unchanged by this branch. The commands above
are the chain in order; each stage reads only committed receipts or the read-only data
symlinks, and each writes a receipt whose metadata records the git SHA it ran at.

## 7. Pointers and integrity

- Paper upgrade plan: `docs/paper_upgrade_plan.md`, section-anchored to `paper/main.tex`,
  including the list of claims to delete or qualify.
- Cascade memo: `docs/cascade_memo.md`, three extraction candidates in priority order with
  the conditions each has to meet.
- Figures: the four Track A renders (latency and throughput against k, with the model
  overlay) are copied to `paper/figures/frontier/` as
  `trackA_{books,fb,osm_cellids,wiki_ts}_serialized.{pdf,png}` and are referenced by the
  upgrade plan. `paper/main.tex` is untouched.

### Integrity block

| check | result |
| --- | --- |
| U+2014 and U+2013 in files authored here | 0 in `FRONTIER_REPORT.md`, `docs/paper_upgrade_plan.md`, `docs/cascade_memo.md` |
| U+2014 in the tracked tree (`git grep -nP '\x{2014}'`) | 0 matches anywhere |
| U+2013 in the tracked tree (`git grep -cP '\x{2013}'`) | 41 matches, all pre-existing and left unchanged: `artifacts/proofs/sanity_check.md` 27, `artifacts/proofs/citations_audit.md` 13, `artifacts/proofs/sosd_provenance.md` 1. None in `docs/frontier_*.md`, `paper/`, or any file this thread authored |
| `git status --short` | empty, at the commit that carries these files |
| tracked content, `951c1c4` against this commit | 2,987,486 bytes (2.85 MB) to 32,541,465 bytes (31.03 MB), delta +28.18 MB: receipts 26.46 MB, figures 0.57 MB, new documents 0.07 MB. Under the 3 GB crew cap by two orders of magnitude |
| working tree size | 32 MB excluding `build/` and `.git` |
| `artifacts/proofs/frontier` size | 28 MB on disk (trackA 13 MB, falsify 8.8 MB, trackB 4.5 MB, cause 380 KB) |
| branch and HEAD | `frontier/mlp-codesign`, fast-forward `4610462..42eaff8`. The checks above were run at `42eaff8`; the only later change is the wording of this block, and no build directory or scratch file is left in the tree |
| `phase2-release` | `git log origin/phase2-release -1` is still `951c1c4`, unmodified since the branch was cut |
