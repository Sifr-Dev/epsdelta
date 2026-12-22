# Frontier MLP harness

`epsdelta_frontier` measures per-lookup lower_bound latency for five exact
indexes (binary search, Eytzinger, TLX B+ tree, PGM, two-stage RMI) under an
explicit k-way software state machine, so memory-level parallelism is set by
the harness instead of by the out-of-order window of the core. It is a new
target in the existing CMake project; `epsdelta_benchmark`,
`epsdelta_correctness` and `epsdelta_tail_verify` are unchanged.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8 --target epsdelta_frontier epsdelta_frontier_selftest
ctest --test-dir build -R frontier_selftest
```

The two external dependencies are reused from an existing checkout by copying
them into `build/_deps/` first (`pgm_index-src`, `tlx-src` with their `.git`
at the pinned SHAs), exactly as the top-level CMake already does.

## Run

Always through the window wrapper, which takes the exclusive crew lock
(`/home/sifr/.capy/work/epsdelta-bench.lock`), raises governor and EPP to
`performance`, pins the process to one core, and restores both from an
EXIT/INT/TERM trap:

```bash
scripts/frontier_run.sh ./build/epsdelta_frontier \
  --files /home/sifr/.capy/work/epsdelta-data/books_200M_uint64.bin \
  --n 20000000 --indexes binary,eytzinger,tlx,pgm,rmi \
  --k 1,4,16,32 --shapes batch,serialized,pipelined,two-stage \
  --kinds existing,missing --queries 50000 --reps 3 --warmup 1 --seed 42 \
  --out results/frontier/books_20m_probe.json \
  --csv results/frontier/books_20m_probe.csv
```

Other modes:

```bash
scripts/frontier_run.sh ./build/epsdelta_frontier --perf-probe --out results/frontier/perf_probe.json
scripts/frontier_run.sh ./build/epsdelta_frontier --probe-memory --out results/frontier/memory_probe.json
scripts/frontier_run.sh ./build/epsdelta_frontier --perf --files <bin...> --n 5000000 \
  --perf-indexes binary,eytzinger,tlx,rmi --perf-ks 1,16 \
  --perf-shapes batch,serialized --perf-queries 30000 --perf-iters 5 --perf-reps 3 \
  --out results/frontier/perf_counters.json
```

## Execution shapes

| shape | what runs | supported |
| --- | --- | --- |
| `batch` | plain for-loop, one `index->lower_bound` per query, timer pair around each call. This is the paper's protocol and the reference point for every ratio. | all indexes |
| `serialized` | explicit k-lane state machine. Each lane owns its own algorithm state (`lo/hi`, Eytzinger `slot/rank`, RMI `bucket/window`, PGM `window`) and advances by exactly one dependent memory probe per turn, round-robin. | binary, eytzinger, pgm, rmi |
| `pipelined` | same state machine plus a software prefetch of the lane's next dependent probe issued right after the current one, so requests for the next level of every lane are in flight. | binary, eytzinger, pgm, rmi |
| `two-stage` | model indexes only: stage 1 (model evaluation) for every lane first, then stage 2 (bounded window search) round-robin across lanes. | pgm, rmi |

TLX exposes no inspectable search state, so it is measured in `batch` only and
the receipt marks `stepper: false` for it. For RMI, stage 1 is a stepwise
bucket search (`stage1_granularity: stepwise_bucket_search`). The PGM wrapper's
stage 1 is a single opaque `search()` call (`stage1_granularity: opaque_call`),
so for PGM `two-stage` and `serialized` coincide by construction; that is
recorded rather than hidden.

## Timing and correctness

* Timer: `lfence; rdtsc` around each lane's full lookup, converted with a
  per-invocation TSC calibration. A null stepper is pushed through the same
  kernel at every k to record the timer and loop floor (`null_overhead_ns`).
* Oracle: every query of every (index, kind) is compared against
  `std::lower_bound` on the deduped array before any timing counts, for the
  batch path and for the stepper path. A single mismatch writes a receipt with
  `valid: false`, records the first failure, and exits 4.
* Per-record output: count, mean, p50, p95, p99, min, max, wall time,
  throughput (queries per ns), probes, model fallbacks, and the matching null
  floor. Per-group summary: median/IQR/min/max over the per-repetition means,
  median p50/p95/p99, `iqr_rel`, a `noisy` flag, and `ratio_to_batch`.
* Interleaving: repetitions are the outer loop and every shape/k of a group is
  re-measured inside each repetition, so paired A/B/A/B comparisons happen
  inside one window. Comparisons across windows are not made.
* `iqr_rel = IQR(mean over reps) / median(mean over reps)`; a group above
  `--iqr-max-rel` (default 0.25) is flagged `noisy` in the summary and must be
  rerun before it is quoted.

## Quiet-host gate

Refuses to time (exit 3, receipt marked `valid: false` with a reason) when

* the 1-min load average *external to this process* exceeds `--max-load`
  (default 2.0). The harness runs one busy thread, which itself contributes
  about 1.0 to the load average, so the comparison is
  `loadavg_1m - 1.0 <= 2.0`; both raw and effective values are recorded;
* any foreign process is above `--max-competitor-pct` percent CPU (default 15,
  from `ps -eo pcpu=,pid=,args= --sort=-pcpu`, excluding this process and its
  parent);
* (soft) the idle pointer-chase floor after the window drifts more than 2x from
  before; this sets `invalid_reason` without aborting.

The receipt also records governor and EPP before/after, `scaling_cur_freq`
min/max/mean before/after, TSC GHz, nproc, the top competitors, and the idle
floor in ns per dependent access.

## Receipt schema

```json
{
  "schema": "epsdelta.frontier.harness/1",
  "tag": "...",
  "metadata": {
    "git_sha": "...", "git_branch": "...", "timestamp": "...Z", "hostname": "...",
    "nproc": 16, "dataset": "...", "n": 20000000, "seed": 42,
    "queries_per_kind": 50000, "reps": 3, "warmup": 1,
    "ks": [1, 4, 16, 32], "shapes": ["batch", "serialized", "pipelined", "two-stage"],
    "kinds": ["existing", "missing"],
    "timer": "lfence+rdtsc", "ns_per_tick": 0.323, "tsc_ghz": 3.09,
    "null_overhead_ns": {"batch": 21.0, "kway": {"1": 38.3, "4": 134.5}},
    "idle_floor_ns_per_access": {"before": 1.68, "after": 1.67},
    "loadavg_before": "...", "loadavg_after": "...",
    "loadavg_1m_effective_before": 1.04, "loadavg_1m_effective_after": 1.12,
    "self_thread_correction": 1.0, "max_load_threshold": 2.0,
    "max_competitor_pct_threshold": 15.0, "max_competitor_pcpu_before": 10.4,
    "competitors_before": [{"pcpu": 10.4, "args": "..."}],
    "governor_before": "performance", "governor_after": "performance", "epp_before": "performance",
    "freq_khz_before": {"min": 0, "max": 0, "mean": 0},
    "pinned_cpu": 2, "oracle_checked": 500000, "oracle_mismatches": 0,
    "oracle_first_failure": "", "valid": true, "invalid_reason": "",
    "indexes": [{"index": "pgm", "label": "pgm(eps=64)", "build_ms": 0.0,
                 "total_bytes": 0, "index_only_bytes": 0,
                 "stage1_granularity": "opaque_call", "stepper": true}]
  },
  "records": [{"dataset": "...", "n": 20000000, "index": "binary", "label": "binary",
               "k": 16, "kind": "existing", "shape": "serialized", "rep": 0,
               "count": 50000, "mean_ns": 0.0, "p50_ns": 0.0, "p95_ns": 0.0,
               "p99_ns": 0.0, "min_ns": 0.0, "max_ns": 0.0, "wall_ns": 0.0,
               "throughput_q_per_ns": 0.0, "fallbacks": 0, "probes": 0,
               "null_overhead_ns": 0.0}],
  "summary": [{"dataset": "...", "index": "binary", "k": 16, "kind": "existing",
               "shape": "serialized", "reps": 3, "mean_ns_median": 0.0,
               "mean_ns_q1": 0.0, "mean_ns_q3": 0.0, "mean_ns_iqr": 0.0,
               "mean_ns_min": 0.0, "mean_ns_max": 0.0, "p50_ns_median": 0.0,
               "p95_ns_median": 0.0, "p99_ns_median": 0.0, "min_ns_median": 0.0,
               "max_ns_median": 0.0, "throughput_q_per_ns_median": 0.0,
               "iqr_rel": 0.0, "noisy": false, "ratio_to_batch": 0.0,
               "fallbacks": 0}]
}
```

Per-lane latency is the time from the lane's first probe to its completion,
which for k > 1 includes the other lanes' interleaved work; the cross-lane
throughput (`throughput_q_per_ns`) is the quantity to compare when k grows.

## Hardware counters

`--perf-probe` writes `results/frontier/perf_probe.json` with the verbatim
result of every candidate event on this host. Status on mobilis
(AMD Ryzen 7 7435HS, kernel perf 7.3.6, `perf_event_paranoid = 1`):

* working: `cycles`, `cycles:u`, `instructions`, `cache-references`,
  `cache-misses`, `branch-misses`, `stalled-cycles-frontend`,
  `ls_not_halted_cyc`, `ls_dispatch.ld_dispatch`,
  `ls_mab_alloc.all_allocations`, `ls_alloc_mab_count`,
  `ls_inef_sw_pref.mab_mch_cnt`, `l2_cache_misses_from_dc_misses`,
  `l2_cache_req_stat.ls_rd_blk_c`, `ls_dmnd_fills_from_sys.ext_cache_local`,
  `ls_dmnd_fills_from_sys.mem_io_local`, `ls_any_fills_from_sys.int_cache`,
  `ls_l1_d_tlb_miss.all`, `l2_latency.l2_cycles_waiting_on_fills`,
  `ex_ret_brn_misp`, `ex_ret_instr`, `ic_fw32`;
* unsupported on this kernel/PMU (verbatim errors in the JSON):
  `stalled-cycles-backend` (`<not supported>`), `LLC-loads` and
  `LLC-load-misses` (`<not supported>`, Intel event names),
  `mem_load_retired.l3_miss` (`<not supported>`),
  `de_no_dispatch_per_system_control` (`Bad event name`).

Counter groups are limited to five events per `perf stat`: a sixth event makes
perf print `<not counted>` for every event at 0.00 percent enabled, with no
error message on stderr. The two shipped groups are

* `core`: `cycles:u`, `instructions`, `l2_cache_misses_from_dc_misses`,
  `ls_mab_alloc.all_allocations`, `ex_ret_brn_misp`;
* `fill`: `cycles:u`, `ls_not_halted_cyc`,
  `ls_dmnd_fills_from_sys.ext_cache_local`, `ls_dispatch.ld_dispatch`,
  `ls_l1_d_tlb_miss.all`.

`--perf` wraps a warm-up `perf stat` run, then `--perf-reps` (default 1)
baseline/measure pairs. A baseline run performs load, build and warmup but no
measured loop; the measured run passes over the loop `--perf-iters` times
(default 5). `counters_per_iter = median over pairs of (measure - baseline) /
iters`, next to the latency numbers of the same configuration. The first
baseline of each configuration is discarded so cold-start effects do not leak
into the subtraction. Counter values remain a single-window estimate (they are
event counts, not latency percentiles), so quote them with the pair count and
expect a few percent of run-to-run spread.

`--probe-memory` is the userspace fallback and cross-check: a dependent
pointer-chase latency sweep from 1 KiB to 512 MiB and a streaming read sweep,
written to `results/frontier/memory_probe.json`.
