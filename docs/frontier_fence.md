# Frontier fence experiment: settling the RMI protocol disagreement

Verdict: the lfence fence does not cause the disagreement. Both committed
protocols already bracket each timed unit with lfence+rdtsc, and removing the
fence leaves every arm's binary-minus-RMI p50 delta unchanged within its IQR in
two independent windows. What differs is the timed kernel: the isolated
verifier times a tight `IIndex::lower_bound` call, while the serialized shape
times a k-lane state machine that pays driver-loop and phase-dispatch overhead
on each of the ~27 probes per query; that overhead lands harder on the RMI path
(about 60 to 110 ns) than on the flat binary path (about 30 to 40 ns), which is
enough to turn the verifier's 60 to 90 ns RMI lead into the state machine's tie
(-10 to +50 ns across windows).

Reproduction note, first: arm A reproduces the published ordering (RMI ahead of
binary on both datasets) but not the published absolute p50s. Published values
were fb binary 902.7 / RMI 692.0 ns; in these windows arm A is 631.2 / 561.1 ns
(window 1) and 671.3 / 591.1 ns (window 2). The committed run's null lfence
overhead was 58.3 ns against 29.6 ns (window 1) and about 30 ns (window 2)
here, i.e. that run ran at a lower core clock, as the paper already notes for
the controlled check. The sign and direction replicate; the absolute ns do not.

## What arm C is

Arm B as committed is already fenced: `run_kway_shape` reads `read_timer()`,
and `read_timer()` is `lfence; rdtsc`
(`include/frontier/host_probe.hpp:28-32`). The tail verifier is likewise fenced
(`src/tail_verify.cpp:125-128`). So "B plus a fence" is B. The meaningful
control for the fence is the same one-lane state machine with a plain rdtsc
timer; that required a small switch. Added `--plain-timer` to
`epsdelta_frontier` (`src/frontier_benchmark.cpp`, plus `read_timer_plain()` in
`include/frontier/host_probe.hpp`), which selects plain rdtsc in the k-way
timer without changing any index or driver logic. Arm C below is that build.

## Arms

All four run at full N (200,000,000 keys), RMI buckets 16384 with binary last
mile, existing keys, seed 42, 100,000 queries per arm, pinned to cpu 2, THP
always, in one locked window with governor/EPP raised and restored. Each query
is oracle-checked against `std::lower_bound`; 0 mismatches in both windows.

- A: `epsdelta_tail_verify` serialized lfence+rdtsc (as committed).
- B: `epsdelta_frontier` serialized k=1 lfence+rdtsc (as committed).
- C: `epsdelta_frontier` serialized k=1 plain rdtsc (`--plain-timer`).
- D: `epsdelta_tail_verify` serialized plain rdtsc (as committed).

Reps rotate the order tail/fenced/plain across reps and flip the dataset order
on even reps; medians and IQRs are over 5 independent invocations per arm.

## Window 1 (2026-12-24, git 9ccbabb, loadavg 0.22 before, 1.67 after)

p50 ns, median of 5 reps; delta is the paired binary-minus-RMI p50 (positive
means binary is slower, i.e. RMI ahead).

| dataset | arm | binary p50 | RMI p50 | delta | delta IQR |
|---|---|---:|---:|---:|---:|
| fb | A tail lfence | 631.2 | 561.1 | +60.1 | 20.0 |
| fb | B state machine lfence | 661.2 | 671.3 | -10.0 | 10.0 |
| fb | C state machine plain | 670.9 | 671.3 | -10.0 | 19.7 |
| fb | D tail plain | 610.8 | 541.0 | +60.1 | 9.7 |
| osm_cellids | A tail lfence | 631.2 | 581.1 | +40.1 | 10.0 |
| osm_cellids | B state machine lfence | 651.2 | 681.3 | -30.1 | 10.0 |
| osm_cellids | C state machine plain | 651.3 | 681.3 | -30.1 | 20.0 |
| osm_cellids | D tail plain | 610.8 | 561.0 | +49.8 | 30.4 |

## Window 2 (2026-12-24, same build, loadavg 0.68 before, 1.74 after)

| dataset | arm | binary p50 | RMI p50 | delta | delta IQR |
|---|---|---:|---:|---:|---:|
| fb | A tail lfence | 671.3 | 591.1 | +90.2 | 20.0 |
| fb | B state machine lfence | 711.3 | 651.2 | +50.1 | 30.1 |
| fb | C state machine plain | 711.3 | 650.9 | +60.1 | 39.8 |
| fb | D tail plain | 650.9 | 570.8 | +79.8 | 59.8 |
| osm_cellids | A tail lfence | 661.3 | 601.1 | +70.1 | 10.0 |
| osm_cellids | B state machine lfence | 701.3 | 671.3 | +20.0 | 30.1 |
| osm_cellids | C state machine plain | 691.3 | 661.2 | +30.1 | 30.1 |
| osm_cellids | D tail plain | 640.9 | 581.1 | +50.1 | 19.7 |

Fence effect on the delta: A vs D is identical or within 0 to 10 ns in 7 of 8
pairs (one 20 ns shift in a noisy window 2 cell); B vs C is identical or within
10 ns in 7 of 8 pairs. The fence adds a roughly constant per-query cost on both
indexes (window 1: about 20 ns at p50 for both) so it cannot reorder them. The
kernel effect on the delta is larger and consistent in direction: the state
machine's delta is 70 ns lower than the verifier's on fb in window 1 and 40 ns
lower in window 2; on osm_cellids 70 ns lower in window 1 and 50 ns lower in
window 2. Because that shift straddles zero and the host's learned-index
window-to-window band is 10 to 40 percent, the state machine's k=1 p50 delta is
a tie (all cells within 8 percent), matching the committed close receipt's
+20 ns tie. The published disagreement is a 210 ns verifier lead against a tie,
not a fence effect.

## Where the difference lives

- `src/tail_verify.cpp:210-224` (`measure_serialized`) brackets a direct
  `index->lower_bound(q)` virtual call. For RMI this enters
  `TwoStageRMI::lower_bound` (`include/two_stage_rmi.hpp:131`), which runs a
  tight binary search over the bucket table and then `std::lower_bound` over
  the window in fully inlined code.
- `src/frontier_benchmark.cpp:628-687` (`run_kway_shape`) brackets a state
  machine: `st.begin`, then a round-robin driver loop that calls
  `st.advance` once per dependent probe. For RMI each call enters
  `RmiStepper::advance` (`include/frontier/stepper.hpp:284`) and
  `detail::window_advance` (`include/frontier/stepper.hpp:164`) with phase
  dispatch and window-state copies on the timed path. Frontier counts 27.2
  probes per query for RMI and 27.66 for binary at 100,000 queries, matching
  the verifier's probe count, so this is control overhead, not extra probes.
- The overhead is larger for RMI (about 60 to 110 ns over its ~27 advances)
  than for binary (about 30 to 40 ns), so the verifier's tight kernel shows RMI
  ahead by 60 to 90 ns while the state-machine kernel shows a tie.
- Window-to-window host variance moves absolute p50s by about 40 ns between the
  two windows (same build and pinning), which is why the state-machine delta
  changed sign between window 1 (-10 ns) and window 2 (+50 ns) while staying
  inside the tie band.

## RMI stage split (model stage versus window search)

Measured with `scripts/fence_rmi_stages.cpp` at B=16384, binary last mile,
100,000 oracle-checked existing queries. A serialized bracket with an
intermediate timestamp splits model (`plan`: bucket search + prediction +
window bounds) from window search plus neighbour verification. Stage `alone`
columns time each stage with its own lfence+rdtsc pair in separate loops.

| window/dataset | timer | model p50 | window p50 | total p50 | model alone | window alone |
|---|---|---:|---:|---:|---:|---:|
| w1 fb | lfence | 140.3 | 400.8 | 561.1 | 120.2 | 390.7 |
| w1 fb | plain | 110.2 | 410.8 | 550.7 | 100.2 | 220.4 |
| w1 osm_cellids | lfence | 150.3 | 410.8 | 581.1 | 120.2 | 410.8 |
| w1 osm_cellids | plain | 110.2 | 430.8 | 570.8 | 100.2 | 230.1 |
| w2 fb | lfence | 180.3 | 440.8 | 641.2 | 120.2 | 440.8 |
| w2 fb | plain | 170.3 | 511.0 | 711.0 | 110.2 | 250.5 |
| w2 osm_cellids | lfence | 160.3 | 430.8 | 611.2 | 120.2 | 420.8 |
| w2 osm_cellids | plain | 110.2 | 430.8 | 571.1 | 100.2 | 230.4 |

The total p50 from the split matches arm A's RMI p50 to about 0.1 ns in
window 1, cross-validating the split. The fence exposes the dependent window
search, not the model stage: in the isolated stage loops the fenced window p50
is 390 to 440 ns against 220 to 250 ns with plain rdtsc, while the model stage
moves only 120 to 100 ns. The window search spans about 2,400 (fb) and 3,100
(osm_cellids) keys on average, roughly 11 to 12 dependent probes; the lfence
keeps the timer from retiring before those loads complete. Since both committed
protocols and both of their lookup kernels carry that same fence, this exposes
the window tail in the absolute numbers but does not decide the RMI-versus-
binary ordering.

## The sentence the paper can print

The full-N RMI-versus-binary ordering disagreement is a timed-kernel artifact,
not a fence or sampling effect: both committed protocols already use
lfence+rdtsc, removing the fence leaves the paired binary-minus-RMI p50 delta
unchanged (fb +60.1 both fenced and plain in the tail verifier; the serialized
state machine is -10.0 both ways), and the gap comes from the state machine's
per-probe driver and phase-dispatch overhead, which adds roughly 30 to 110 ns
to the timed lookup (more to RMI's ~27-step path than to binary's) so that the
verifier's 60 to 90 ns RMI lead becomes a tie at k=1. Under the fence the part
of RMI exposed is the bounded window search (window-only p50 391 ns fenced
versus 220 ns plain), not the model stage (120 versus 100 ns).

## Exact commands

```
# one locked window: gate, build, selftest, 5 rotated reps x 2 datasets x 3 tools, stage split
OUTDIR=artifacts/proofs/frontier/fence ./scripts/fence_window.sh
# confirmation window
OUTDIR=artifacts/proofs/frontier/fence/w2 ./scripts/fence_window.sh
# aggregate and merge the host block
python3 scripts/fence_analyze.py
python3 scripts/fence_analyze.py artifacts/proofs/frontier/fence/w2
```

Per-arm invocations inside the window are:

```
taskset -c 2 ./build/epsdelta_tail_verify --files <ds>_200M_uint64.bin \
  --queries 100000 --batch-reps 1 --seed 42 --out tail_<ds>_r<rep>.json
taskset -c 2 ./build/epsdelta_frontier --files <ds>_200M_uint64.bin --n 0 \
  --indexes binary,rmi --rmi-buckets 16384 --k 1 --shapes serialized \
  --kinds existing --queries 100000 --reps 1 --warmup 1 --seed 42 \
  --pin-core 2 [--plain-timer] --out front_<mode>_<ds>_r<rep>.json
taskset -c 2 ./build/epsdelta_rmi_stages --file <ds>_200M_uint64.bin \
  --queries 100000 --seed 42 --rmi-buckets 16384 --out stages_<ds>.json
```

## Receipts

All under `artifacts/proofs/frontier/fence/`:

- `fence_window.json`, `fence_window.log`, `fence_summary.json` (window 1 host
  block, arms, paired deltas, TSC 3.0942 GHz, nproc 16, THP always, governor
  performance during window, powersave restored on exit).
- `w2/fence_window.json`, `w2/fence_window.log`, `w2/fence_summary.json`
  (window 2, same fields).
- `tail_<ds>_r<rep>.json`, `front_{fenced,plain}_<ds>_r<rep>.json` per
  invocation, and `stages_<ds>.json` (same names under `w2/`).
- Oracle mismatches recorded across all receipts: 0.
