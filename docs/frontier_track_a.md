# Track A: the MLP concurrency curve k* and a predictive T(k) model

This document is the pre-registration, the control result, the model, the
out-of-sample tables, and the verdict for Track A of the epsdelta frontier.
The pre-registered grid in the next section was committed before the main
sweep was run.

## 1. Pre-registered grid

Fixed before the main sweep. No k point was added or dropped after seeing
results, no dataset was dropped, and no repetition was discarded except for
runs the harness itself marked invalid (quiet-host gate or IQR above 0.25).

| item | value |
| --- | --- |
| datasets | books, fb, osm_cellids, wiki_ts at n = 50,000,000 |
| full-size confirmation | fb and osm_cellids at n = 200,000,000 (all keys, no --n) |
| indexes | binary, eytzinger, pgm, rmi, plus tlx as batch-only reference |
| k grid | 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64 |
| kinds | existing, missing |
| shapes | serialized, pipelined, plus two-stage for pgm and rmi; batch rows at every k as the reference |
| queries | 20000 per kind |
| reps | 5, interleaved A/B inside one receipt |
| seed | 42 |
| warmup | 1 |
| pinning | taskset cpu 2 |
| index parameters | pgm eps 64, rmi 1024 buckets, binary last mile |

Hypotheses under test:

* H1 (crossover): the ranking of serialized/stepper latency and throughput
  between a comparison-based index (binary, eytzinger) and a learned index
  (pgm, rmi) changes sign at some finite concurrency depth k*, because the
  learned index pays a compute cost c per query that concurrency cannot hide
  while its dependent-probe chain d is short.
* H2 (closed form): a latency model of the form
  T_i(k) = d_i * L0_i * g(k) + c_i, with d_i and c_i structural inputs and
  g(k) one global concurrency response, predicts T_i(k) within 15 percent
  out of sample and picks the throughput winner at least 90 percent of the
  time, beating the trivial heuristic "the k=1 winner stays the winner".

## 2. Step 0 control: the stepper must be O(1) per lane per round

Gate for every other number in this document. If instructions per query grow
with k, the k curve measures driver overhead instead of memory behaviour.

Method: `--perf` mode (hardware counters around the inner harness, baseline
subtracted), one dataset (books, n = 50M), indexes binary, eytzinger, pgm,
rmi, k in 1, 8, 32, shape serialized plus the batch reference, 20000 queries
per iteration, 10 iterations per measured run.

Result: see section 4.

## 3. Analysis plan

1. Features come from receipts and counters only, never from the timing
   outcome:
   * d_i: dependent probes per query, read from the harness `probes` field at
     k = 1 (the stepper advances once per dependent probe), cross-checked
     against the algorithmic depth ceil(log2 n) minus the cache-resident top
     levels for the comparison indexes.
   * miss probability: `ls_dmnd_fills_from_sys.mem_io_local` per dispatch
     (`ls_dispatch.ld_dispatch`), from the `fill` counter group.
   * L0_i: mean probe latency predicted from the userspace footprint probe
     (`--probe-memory`, L1/L2/L3/DRAM dependent latencies) and the measured
     miss probability, so it is measured, not fitted.
   * c_i: model and window compute per query in cycles, from
     cycles - d * L0 decomposition against measured counters.
2. Two candidate response forms, both with three global parameters fitted on
   two datasets and validated on the two held-out datasets:
   (a) L(k) = L0 * (1 + a * (k / k_sat)^p);
   (b) L(k) = L0 + b * max(0, k / k_sat - 1).
3. Success bar: out-of-sample relative error on T(k) <= 15 percent and
   winner-rank accuracy >= 90 percent on both held-out datasets, against the
   "k = 1 winner stays winner" baseline.
4. Synthetic distributions (Pareto, lognormal, piecewise linear, noisy step)
   are the falsification set: the model is fitted on real data only and then
   predicts winners on synthetic data at k in 1, 4, 16, 64.

## 4. Control result

Filled in after the control run (see the CSV under artifacts/proofs/frontier/trackA/).

## 5. Model and out-of-sample results

Filled in from scripts/frontier_model.py.

## 6. Verdict

One of: breakthrough / systems upgrade / negative.
