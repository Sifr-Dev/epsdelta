# Close-out: RMI bucket reconciliation and DRAM line-fill attribution

Two measurements close out this branch: item G3 of `docs/paper_upgrade_plan.md` (the
paper's tail-latency reversal puts RMI ahead of binary search at full N, sampled at RMI
buckets B=16384, while every frontier window ran RMI at B=1024) and Section B's
unexplained share of the binary-versus-Eytzinger gap at k=32.

**Verdict, Measurement 1 (RMI at B=16384, full N):** not measured. No window on this host
met the crew quiet-host condition during this thread, so there is no receipt and no
statement about whether RMI's serialized p50 is ahead of binary's at B=16384. The G3
sentence therefore stays qualified as the plan has it, pending a window on a quiet host.

**Verdict, Measurement 2 (DRAM line fills at k=32):** not measured, same cause. No
per-query counter receipt exists for fb at n=50,000,000 or at full N from this thread.

Both verdicts are the honest reading of the receipts: there are none, and the reason is
recorded below with the sampled evidence.

## Why no window opened

A workload outside the crew has held the host since 04:45 local: another of the person's
projects, `/home/sifr/ternary-collapse`, running
`.venv/bin/python -m tcollapse.engine.train` workers (three to four at 95 to 100% CPU each,
respawning) and a full `pytest tests/` suite. Its sweep log shows `[6/60]` configurations of
about 8.4 minutes each, so the load has hours left to run and no lull was reachable inside
this thread's time box.

Because the batch of that workload floats across cores, it also lands on cpu2 and cpu3, the
pinned core pair, which is the condition that actually decides whether a cpu2-pinned
measurement is valid. The gate samples say so directly.

| attempt sequence | rule in force | outcome | evidence |
| --- | --- | --- | --- |
| 04:32 to 04:51, six windows | crew rule, harness gate | refused every time | loadavg 18.75, 13.95, 7.28, 3.71, 2.20; then competitor at 47.8% |
| 05:11 to 05:40, one window | crew rule, prewait at loadavg <= 2.0 | timed out after 40 minutes | loadavg 2.0 to 6.9 throughout |
| 05:41 to 05:45, three windows | deviation, loadavg <= 3.5 | refused before admission | loadavg 3.73, 3.56, 3.61 |
| 05:46 to 05:56, one window | core_pair_only | never a single qualifying sample | 53 samples: loadavg 3.17 to 4.06, cpu2 6.3 to 31.6% busy, busiest foreign process 77 to 100% CPU |

The core-pair condition failed on both of its terms: cpu2 never fell to 5% busy or below in
any sample, and no foreign process was below 15% CPU in any sample. Under the Captain's
ruling of 2026-12-23 a window with either failure is invalid, and patching it is not
allowed, so the measurements were not run at all rather than run invalid.

## The three gate rulings this thread operated under

1. Crew rule (`CREW.md`): 1-minute loadavg at or below 2.0 and no competing process above
   15% CPU before timing, governor and EPP raised inside a restore trap, cpu2 pin, paired
   interleaved comparisons inside one window.
2. Recorded deviation, Captain ruling of 2026-12-23: loadavg at or below 3.5 with the same
   core-pair, competitor and twelve-sample requirements, allowed only after two strict
   attempts fail, and named in the receipt as `gate: deviation_recorded`.
3. Second and last loosening, Captain ruling of 2026-12-23: `gate: core_pair_only`, no
   loadavg condition at all, with cpu2 and cpu3 at or below 5% busy for twelve consecutive
   samples, no foreign process above 15% at window start, in-window core-pair sampling,
   null floors before and after, loadavg recorded rather than gated, and absolute
   nanoseconds from such a window labelled co-resident and never compared against the 50M
   or earlier full-N receipts.

Ruling 3 was granted on the rationale that a per-query event count is invariant to
bandwidth contention and that a paired within-window binary-minus-RMI delta cancels
contention that slows both indexes. It still requires the core pair itself to be clean;
that is the condition that failed.

## What is ready, and how the measurements run

Everything except the timing was built and verified in this thread, so a quiet host turns
the two measurements into two commands.

Harness change (one, in `src/frontier_benchmark.cpp`): the repetition loop now alternates
the index order every repetition (rep 0 measures binary then RMI, rep 1 measures RMI then
binary), so a paired delta comes from adjacent samples and a first-mover advantage cannot
bias it. The previous loop measured every index in a fixed order in every repetition. This
only makes the interleaving the harness documentation already claims true for an index
pair; no measurement path changes.

New scripts, all in `scripts/`:

| script | what it does |
| --- | --- |
| `close_window.sh` | the window wrapper: crew flock, governor and EPP raised to performance with an EXIT/INT/TERM restore trap, timed code pinned to cpu2, window receipt with git SHA, ISO times, loadavg, governor/EPP, THP, SMT sibling and verbatim log. Identical to `cause_window.sh` except that it records the host load instead of refusing on it, because admission is decided inside the window |
| `close_window_payload.py` | the in-window gate (three modes, every sample kept), the in-window cpu2/cpu3 sampler, and the merge of the gate block into the measurement receipt under `gate` |
| `close_run.sh` | attempts a window, escalating strict to deviation to core_pair_only, and treats a window as done only when its receipt rc is 0 |
| `close_analyze_rmi.py` | Measurement 1 tables: p50, mean, p99 per index, the paired per-repetition binary-minus-RMI difference on p50 and mean with its IQR, the median-of-medians ratio and the median paired ratio |
| `close_analyze_fill.py` | Measurement 2 tables per query: DRAM fills from local memory, fills from a foreign cache, L2 misses from data-cache misses, L2 read blocks, L1 DTLB misses, mispredicts, instructions, cycles, plus the per-fill service time taken from the same window's idle pointer chase |

Measurement 1, one window per dataset:

```bash
MODE_FORCE=core_pair_only GATE_TIMEOUT=1200 scripts/close_run.sh \
  close_rmi_b16384_fb_nfull artifacts/proofs/frontier/close/payload_rmi_fb.txt 2
MODE_FORCE=core_pair_only GATE_TIMEOUT=1200 scripts/close_run.sh \
  close_rmi_b16384_osm_nfull artifacts/proofs/frontier/close/payload_rmi_osm.txt 2
```

Payload contents, for the record (full N, no `--n`, so all 200M keys):

```bash
./build/epsdelta_frontier --files /home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin \
  --n 0 --indexes binary,rmi --k 1,32 --shapes serialized,batch --kinds existing \
  --queries 20000 --reps 5 --warmup 1 --seed 42 --rmi-buckets 16384 --max-load 100 \
  --tag close_rmi_b16384_fb_nfull \
  --out artifacts/proofs/frontier/close/rmi_b16384_fb_nfull.json \
  --csv artifacts/proofs/frontier/close/rmi_b16384_fb_nfull.csv
```

`--max-load 100` disables the harness's own loadavg refusal so that admission is decided in
exactly one place, the wrapper gate whose samples land in the receipt. The harness's
competitor check stays at its default 15%.

Measurement 2, one window per size, counts only:

```bash
MODE_FORCE=core_pair_only GATE_TIMEOUT=1200 scripts/close_run.sh \
  perf_fb_n50m artifacts/proofs/frontier/close/payload_perf_fb50m.txt 2
MODE_FORCE=core_pair_only GATE_TIMEOUT=1200 scripts/close_run.sh \
  perf_fb_nfull artifacts/proofs/frontier/close/payload_perf_fbfull.txt 2
```

Each payload runs `--probe-memory` (idle pointer chase, the null floor) before and after
`scripts/cause_perf.py --indexes binary.serial eytz.serial --ks 1 8 32 --groups dram core4
--queries 20000 --iters 150 --reps 5`, so the null floor before and after and the
per-fill service time come from the same window. The two counter groups are
`dram` = `ls_dmnd_fills_from_sys.mem_io_local`, `ls_dmnd_fills_from_sys.ext_cache_local`,
`l2_cache_misses_from_dc_misses`, `l2_cache_req_stat.ls_rd_blk_c` and `core4` =
`cycles:u`, `instructions`, `ex_ret_brn_misp`, `ls_l1_d_tlb_miss.all`. All eight probe at
100.00% enabled on this PMU; four per group because a fifth event zeroes an AMD group.

Then:

```bash
python3 scripts/close_analyze_rmi.py \
  --receipts artifacts/proofs/frontier/close/rmi_b16384_fb_nfull.json \
             artifacts/proofs/frontier/close/rmi_b16384_osm_nfull.json \
  --out artifacts/proofs/frontier/close/rmi_summary.json
python3 scripts/close_analyze_fill.py \
  --receipts artifacts/proofs/frontier/close/perf_fb_n50m.json \
             artifacts/proofs/frontier/close/perf_fb_nfull.json \
  --floors artifacts/proofs/frontier/close/idle_floor_fb50m_before.json \
           artifacts/proofs/frontier/close/idle_floor_fb50m_after.json \
           artifacts/proofs/frontier/close/idle_floor_fbfull_before.json \
           artifacts/proofs/frontier/close/idle_floor_fbfull_after.json \
  --out artifacts/proofs/frontier/close/fill_summary.json
```

## What the two measurements would say, and what they cannot

Measurement 1 answers one question only: at B=16384, at full N, is RMI's serialized p50
ahead of binary search's, and by how many nanoseconds. The analyzer reports it as a paired
per-repetition difference with its IQR at k=1 and k=32, on both shapes, plus the ratio; a
difference inside the paired IQR is a tie rather than a win. Because the window would be a
core_pair_only window, the absolute nanoseconds are co-resident numbers and are not
comparable with `trackA/sweep_fb_nfull.json`.

Measurement 2 answers one question with arithmetic: whether Eytzinger forces more distinct
DRAM line fills per query than binary search at k=32, by how many lines, and what those
extra lines buy once each fill is priced at the per-fill service time measured in the same
window by the idle pointer chase. The prior thread's counters already show the fill
difference is large (5.68 against 14.43 fills per query at 50M, 9.24 against 18.77 at full
N, from `cause/summary.json`), while the whole k=32 gap is 82.8 ns at 50M and 168.4 ns at
full N; pricing nine extra fills at a full memory latency over-explains the gap several
times over, which is itself the finding: at 32 lanes the extra fills overlap and cannot be
added linearly. This thread did not re-measure its own receipts for that arithmetic.

## Honest limitations of this document

- No measurement receipt exists. Nothing here is a measurement result, and no verdict about
  RMI at B=16384 or about DRAM fills may be quoted from this document.
- The per-sample gate series from the last core_pair_only attempt was overwritten when the
  retry reused the same window log name; the summary numbers above were read from it before
  that. `artifacts/proofs/frontier/close/contention_probe.json` holds a complete series of
  205 samples taken for the record with the same gate over eleven minutes, which is
  evidence of contention, not a measurement window: loadavg 2.44 to 3.74 (median 3.24),
  cpu2 4.1 to 28.6% busy (median 14.4), cpu3 0.0 to 23.5% (median 3.0), busiest foreign
  process 49.5 to 250.8% CPU (median 100.0), and zero samples that qualify. The busiest
  foreign processes at that moment were `tcollapse.engine.train` workers and an nvcc
  front end, both from `/home/sifr/ternary-collapse`.
- Governor and EPP were `performance` when this thread started and are `performance` now;
  every window's trap restored the value it found. Governor, EPP, frequency range, TSC and
  loadavg are recorded in the window receipt
  `artifacts/proofs/frontier/close/windows/close_rmi_b16384_fb_nfull.json`.
