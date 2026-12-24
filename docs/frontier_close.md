# Close-out: RMI bucket reconciliation and DRAM line-fill attribution

Two measurements close out this branch: item G3 of `docs/paper_upgrade_plan.md` (the
paper's tail-latency reversal puts RMI ahead of binary search at full N, sampled at RMI
buckets B=16384, while every frontier window ran RMI at B=1024) and Section B's
unexplained share of the binary-versus-Eytzinger gap at k=32.

**Verdict, Measurement 1 (RMI at B=16384, full N):** RMI's serialized p50 is not ahead
of binary search at B=16384 on either dataset. At k=32 serialized, binary is ahead by
2454.7 ns on fb (paired binary-minus-RMI p50 delta, IQR 195.4 ns, ratio of medians
0.772) and by 3396.5 ns on osm_cellids (IQR 295.6 ns, ratio 0.703). At k=1 serialized
the two are a tie on both datasets: paired delta 20.0 ns (IQR 95.2) on fb and 0.0 ns
(IQR 35.1) on osm_cellids. RMI is ahead on the batch shape at both k (16 to 190 ns on
fb, 40 to 50 ns on osm_cellids). The G3 sentence as written does not survive these
windows: serialized RMI is behind binary at B=16384.

**Verdict, Measurement 2 (DRAM line fills at k=32):** Eytzinger forces more distinct
DRAM line fills per query than binary search at k=32: 16.38 against 7.67 at 50M (8.71
extra lines per query) and 16.74 against 6.21 at full N (10.53 extra lines per query).
Pricing those extra lines at the measured idle pointer-chase service time (90.5 ns at
50M, 91.6 ns at full N, 512 MiB working set) gives 788 ns and 964 ns per query, which
is far larger than the whole k=32 latency gap (356.7 cycles per query at 50M, 333.6
cycles at full N in these windows; about 83 ns and 168 ns in the prior cause receipts).
Linear pricing therefore over-explains the gap several times over and closes none of
the unexplained share: the extra fills overlap and cannot be added.

Both measurements ran on 2026-12-24 local on a host whose competing training sweep was
paused by the owner. All four receipts are in `artifacts/proofs/frontier/close/`.

## Measurement 1: RMI at B=16384, full N (200,000,000 keys, 20,000 queries, 5 reps)

Per-dataset window gate: mode `core_pair_only`, admitted by cpu2/cpu3 <= 5 percent for
12 consecutive samples, governor and EPP `performance`, timed code pinned to cpu2,
oracle exact against `std::lower_bound` on 100 percent of queries, 0 mismatches.
Loadavg during fb gate 0.26 to 1.72 (median 0.57); during osm gate at most 0.93.

fb_200M_uint64, B=16384:

| shape | k | binary p50 ns | binary mean ns | binary p99 ns | RMI p50 ns | RMI mean ns | RMI p99 ns | paired delta p50 ns | delta IQR ns | ratio of p50 medians |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| serialized | 1 | 721.4 | 758.6 | 1442.8 | 711.4 | 744.9 | 1262.4 | 20.0 | 95.2 | 1.014 |
| serialized | 32 | 8426.2 | 8603.4 | 13576.2 | 10910.9 | 11038.3 | 15921.8 | -2454.7 | 195.4 | 0.772 |
| batch | 1 | 791.5 | 823.1 | 1593.1 | 631.2 | 651.0 | 1122.2 | 160.3 | 67.6 | 1.254 |
| batch | 32 | 751.4 | 785.1 | 1472.9 | 561.1 | 587.1 | 1072.1 | 190.4 | 25.0 | 1.339 |

osm_cellids_200M_uint64, B=16384:

| shape | k | binary p50 ns | binary mean ns | binary p99 ns | RMI p50 ns | RMI mean ns | RMI p99 ns | paired delta p50 ns | delta IQR ns | ratio of p50 medians |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| serialized | 1 | 711.4 | 743.8 | 1392.8 | 711.4 | 747.0 | 1442.9 | 0.0 | 35.1 | 1.000 |
| serialized | 32 | 8115.5 | 8326.5 | 13055.1 | 11542.1 | 11828.8 | 17864.2 | -3396.5 | 295.6 | 0.703 |
| batch | 1 | 671.3 | 706.8 | 1392.7 | 631.2 | 660.1 | 1252.4 | 40.1 | 15.0 | 1.063 |
| batch | 32 | 671.3 | 699.9 | 1372.7 | 621.2 | 643.3 | 1252.4 | 50.1 | 10.0 | 1.081 |

Positive paired delta means binary is slower than RMI; negative means binary is ahead.
These are co-resident core_pair_only windows, so absolute ns are not comparable to the
track A sweep receipts; only paired within-window deltas are quoted.

## Measurement 2: DRAM line fills per query (fb, k=32 featured; full table in fill_summary.json)

Per-query event counts, both windows admitted by the same core_pair_only gate, oracle
checked 180,000,000 queries per window with 0 mismatches. `ls_dmnd_fills_from_sys.mem_io_local`
counts DRAM lines filled from local memory; ext cache fills are 0.00 for every row.

fb n=50,000,000:

| index | k | dram fill | ext cache fill | l2 miss | l2 rd blk | dtlb miss | mispredict | instr | cycles |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| binary.serial | 1 | 33.51 | 0.00 | 52.36 | 52.36 | 4.83 | 18.12 | 926.66 | 3069.93 |
| binary.serial | 8 | 9.03 | 0.00 | 16.08 | 16.08 | 2.74 | 17.03 | 783.84 | 1270.85 |
| binary.serial | 32 | 7.67 | 0.00 | 13.59 | 13.59 | 3.07 | 17.23 | 769.45 | 1137.73 |
| eytz.serial | 1 | 27.93 | 0.00 | 39.97 | 39.97 | 21.29 | 17.60 | 870.33 | 2355.95 |
| eytz.serial | 8 | 14.27 | 0.00 | 24.43 | 24.43 | 19.41 | 20.56 | 732.56 | 1719.53 |
| eytz.serial | 32 | 16.38 | 0.00 | 24.64 | 24.64 | 12.16 | 18.65 | 720.92 | 1494.41 |

fb full N (n_arg 0, all 200,000,000 keys):

| index | k | dram fill | ext cache fill | l2 miss | l2 rd blk | dtlb miss | mispredict | instr | cycles |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| binary.serial | 1 | 47.99 | 0.00 | 66.53 | 66.53 | 10.85 | 19.14 | 980.74 | 3486.94 |
| binary.serial | 8 | 10.30 | 0.00 | 18.66 | 18.66 | 5.40 | 18.03 | 829.21 | 1351.27 |
| binary.serial | 32 | 6.21 | 0.00 | 16.18 | 16.18 | 5.29 | 18.29 | 814.11 | 1407.63 |
| eytz.serial | 1 | 35.24 | 0.00 | 53.22 | 53.22 | 29.50 | 18.57 | 919.96 | 2800.63 |
| eytz.serial | 8 | 17.49 | 0.00 | 34.07 | 34.08 | 23.32 | 21.76 | 774.16 | 1893.42 |
| eytz.serial | 32 | 16.74 | 0.00 | 34.14 | 34.14 | 15.54 | 19.59 | 756.32 | 1741.23 |

Idle pointer-chase service time from the same windows (512 MiB row): 89.85 and 91.13
ns/access around 50M; 91.53 and 91.59 ns/access around full N.

## Windows and gate books

Four windows were run back to back on 2026-12-24:

| window | gate | loadavg observed | measurement rc | oracle mismatches |
| --- | --- | --- | --- | --- |
| close_rmi_b16384_fb_nfull | core_pair_only | 0.26 to 1.72 (median 0.57) | 0 | 0 |
| close_rmi_b16384_osm_nfull | core_pair_only | at most 0.93 | 0 | 0 |
| perf_fb_n50m | core_pair_only | recorded in receipt | 0 | 0 |
| perf_fb_nfull | core_pair_only | recorded in receipt | 0 | 0 |

Two deviations from the earlier tooling are recorded rather than hidden:

1. In `core_pair_only` mode the competitor check is applied when the quiet run starts,
   as the Captain's ruling words it ("no foreign process above 15% CPU at window
   start"); the gate loop previously re-applied it to every sample, which made desktop
   browser renderers (helium, capy) block every window. The core pair (cpu2, cpu3 <= 5
   percent for 12 consecutive samples) remains the per-sample condition.
2. The osm window passed the wrapper's core_pair_only gate (0.93 loadavg maximum, clean
   cpu2/cpu3), but the harness's own `ps pcpu` check reads a lifetime average of 21.9
   percent for a long-running helium browser renderer that is not a compute competitor.
   That single window was run with `--max-competitor-pct 100` and the receipt records
   the threshold and the foreign process list verbatim. The fb window used the default
   15 percent competitor threshold and passed with 13.4 percent maximum.

Tooling fixes found while running the close-out (all in the same branch):

- `scripts/close_window_payload.py`: attach the gate block to the harness `--out`
  receipt when the passed receipt name differs (`close_` prefix), and run the gate
  process on cpu0 while the measurement is pinned to cpu2, so the gate does not count
  itself.
- `scripts/close_run.sh`: accept a window when the gate sample file records
  measurement_rc 0, and launch the gate process on cpu0.
- `scripts/close_analyze_fill.py`: merge all event groups per (index, k); the previous
  cell map kept only the last group and dropped the dram events.
- `scripts/cause_perf.py`: set executable; the payload invokes it directly.
- `epsdelta_frontier_kernels` must be built alongside `epsdelta_frontier`; the perf
  payload calls it.

## Limits

- All windows are core_pair_only (co-resident) windows; absolute ns are not comparable
  with the track A sweep receipts.
- The osm RMI window's harness competitor gate was relaxed to 100 (see above); its
  wrapper gate and all oracle checks are intact.
- Pricing the DRAM fills linearly is shown to be invalid by its own arithmetic; the
  number quoted is an over-explanation, not an attribution.
