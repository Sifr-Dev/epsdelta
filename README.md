# Epsilon Delta: Learned Indexes vs. Classic Search

A reproducible C++20 systems study comparing learned indexes (two-stage linear
RMI, PGM-index) against classic exact-search baselines (binary search, TLX
B+-tree) on four real SOSD key distributions: `books`, `fb`, `osm_cellids`, and
`wiki_ts`. The study measures per-query latency, index-only and total memory,
and build-time cost under a leakage-free tuning/held-out protocol.

## Abstract

We ask whether learned indexes beat classic exact-search baselines on real key
distributions, and what each costs in memory and build time. All four methods
are implemented in a shared C++20 harness gated by an independent
`std::lower_bound` correctness oracle before any timing. Hyperparameters are
tuned on a disjoint tuning query set (10M prefixes, seed 777) and every reported
result uses held-out queries (full deduplicated N, seed 42, 7 repetitions).
On held-out batch latency, PGM-index with `eps=64` is fastest on `books`, `fb`,
and `osm_cellids`, and beats binary search on all four datasets in paired
Wilcoxon signed-rank tests. Isolated per-query timing widens the learned margin
on `books` and reverses the RMI-versus-binary ordering on `fb` and
`osm_cellids`; a controlled three-shape check confirms the reversal is a
protocol effect (dependent-load overlap in the batch loop), not a timer or
warmup artifact.

## Key findings

| Method | Latency (ns/query) | Key finding (SOSD held-out queries) |
|---|---:|---|
| PGM-index (`eps=64`) | `232.1-321.5` | Fastest on `books`, `fb`, `osm_cellids`; beats binary search on all 4 datasets (`1.20-1.82x` paired Wilcoxon, `p <= 0.047`) |
| 2-stage linear RMI | `298.8-565.6` | Edges PGM on `wiki_ts`; beats binary search only on `books` and `wiki_ts` (existing queries) |
| Binary search (`std::lower_bound`) | `386.6-436.7` | Zero index-only memory overhead |
| TLX B+-tree (`key, rank` map) | `701.8-845.0` | Slowest everywhere; `10.5625 B/key` index-only (`18.5625 B/key` total) at every `N` |

- PGM-index trades memory and build time for speed: index-only memory is
  0.19-8.51 MB (dataset-dependent), build medians 353-787 ms, and break-even
  against binary search takes 2.23M-5.91M queries.
- The RMI needs 1.31 MB index-only memory and 1753-3808 ms to build; its
  worst-bucket error on `osm_cellids` widens its exact-search window enough for
  binary search to win there under the batch protocol.
- Under isolated per-query timing, the learned margin widens: on `books`, PGM
  p50 is 241.2 ns against binary search's 663.3 ns (2.75x, versus 1.82x for the
  batch median), and PGM's p99 (592.9 ns) stays below binary search's p50.

## Overview

We compare four exact-search methods on the SOSD real key distributions:

- **Binary search** over the sorted key array (classic baseline).
- **B+-tree** (TLX `btree_map<uint64_t, uint64_t>`, classic baseline).
- **Two-stage linear RMI**: a first-stage model selects a second-stage linear
  model that predicts the position; a bounded local search plus fallback to
  binary search guarantees correctness.
- **PGM-index**: piecewise-linear segments with a guaranteed maximum error
  epsilon; prediction plus bounded local search in the epsilon-window.

Correctness is gated first (independent oracle), then we report, per dataset
on held-out queries: latency (ns/query, median + IQR over 7 reps), memory
(index-only and total bytes, and bytes/key under both definitions), and build
time (ms, median), plus PGM-epsilon and RMI-bucket ablations and paired
Wilcoxon signed-rank comparisons with effect sizes. Hyperparameters are tuned
on a disjoint tuning query set; all reported numbers use held-out queries.

## Architecture

```mermaid
flowchart LR
    subgraph data["SOSD data pipeline"]
        D1[books / fb / osm_cellids / wiki_ts]
        D2[manifest: checksums, counts]
        D3[tuning vs held-out query split, seed recorded]
        D1 --> D2 --> D3
    end
    subgraph idx["Indexes (C++)"]
        B1[Binary search]
        B2[B+-tree]
        R1[2-stage linear RMI<br/>bounded search + fallback]
        P1[PGM-index, epsilon guarantee<br/>bounded local search]
    end
    subgraph harness["Benchmark harness"]
        H1[correctness oracle<br/>lower_bound / brute-force check]
        H2[timed runs: warmup, 7 reps,<br/>median + IQR, ordering policy]
        H3[memory accounting:<br/>index-only vs total, bytes/key]
    end
    subgraph out["Analysis & outputs"]
        S1[Wilcoxon paired tests<br/>+ effect sizes]
        F1[figures -> paper/figures/*.pdf]
        A1[artifacts/proofs/<br/>see PROOFS.md]
    end
    D3 --> idx --> harness --> S1 --> F1
    harness --> A1
    S1 --> A1
```

## Repository layout

The tree below shows the top-level layout; see `PROOFS.md` for the
proof-artifact index and evidence pointers.

```
epsdelta/
├── README.md                  # this file
├── PROOFS.md                  # master proof-artifact index (start here for evidence)
├── CMakeLists.txt             # build definition and pinned dependencies
├── paper/                     # manuscript, references.bib, tables/*.tex, figures/*.pdf
│   ├── main.tex               # LIPIcs manuscript source
│   ├── references.bib         # bibliography
│   ├── tables/                # generated table fragments
│   └── figures/               # generated vector PDFs included by the paper
├── include/                   # headers for indexes, harness, and kernels
├── src/                       # C++ indexes, harness, and verification tools
├── tests/                     # correctness and kernel self-tests
├── scripts/
│   ├── reproduce.sh           # one-command rebuild + rerun
│   ├── download_sosd.sh       # resumable, checksum-verified dataset fetch
│   └── ...                    # benchmark, tail, analysis, and macro scripts
├── data/                      # SOSD datasets (fetched, git-ignored)
├── results/                   # raw benchmark and tail outputs
└── artifacts/proofs/          # proof files indexed in PROOFS.md
```

## Pinned dependencies

All dependencies below are pinned and recorded in `CMakeLists.txt`,
`uv.lock`, and `artifacts/proofs/machine_info.txt`.

| Dependency | Role | Version / commit (SHA) | Status |
|---|---|---|---|
| PGM-index (upstream `gvinciguerra/PGM-index`, no release tags) | PGM-index | `c6fcf3d34e55eb0061b01e2f49dfcbdb711f1407` (full HEAD SHA) | pinned via FetchContent |
| TLX (upstream `tlx/tlx`) | B+-tree baseline (`btree_map` key,rank) | v0.6.1, peeled `b6af589954fafd334f2f373b057a8886e1c6abc8` | pinned via FetchContent |
| C++ compiler | all C++ targets | g++ 16.2.1, C++20, `-O3 -DNDEBUG -Wall -Wextra` (our targets) | recorded in `machine_info.txt` |
| CMake | build system | 4.5.1 | FetchContent for PGM/TLX |
| SOSD datasets | real key distributions | Harvard Dataverse doi:10.7910/DVN/JGVF9A (books/fb/osm 200M uint64; wiki_ts deduped 90,437,011); MD5+SHA-256 in `artifacts/proofs/sosd_provenance.md` | verified |
| Python + numpy/pandas/scipy/matplotlib | statistics, figures | analysis runs under uv-managed CPython 3.13.18 (`.venv`; `uv.lock` requires Python >=3.11), host `python3` 3.14.10 per `artifacts/proofs/machine_info.txt`; numpy 2.5.5, pandas 3.1.2, scipy 1.18.1, matplotlib 3.11.2 (`uv.lock`) | pinned |
| TeX Live 2026 (Arch) + LIPIcs v2021.1.3 | paper build | `paper/lipics-v2021.cls` byte-identical from the official LIPIcs v2021.1.3 zip; `plainurl.bst` used from the host TeX Live installation | verified |

Bibliography keys in `paper/references.bib`: `kraska2018rmi`,
`ferragina2020pgm`, `marcus2020sosd`, `kipf2020learned`, `comer1979btree`.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Targets: `epsdelta_core` (library), `epsdelta_benchmark`,
`epsdelta_correctness`, `epsdelta_tail_verify`, and the frontier harness
targets `epsdelta_frontier`, `epsdelta_frontier_selftest`,
`epsdelta_frontier_kernels`, and `epsdelta_frontier_kernel_selftest`. If
PGM/TLX clones fail (offline), they compile to stubs
(`EPSDELTA_HAVE_PGM/TLX=0`) and the harness reports SKIP for those indexes
instead of failing. Set `EPSDELTA_RETRY_HELPER` to wrap dependency clones in a
retry helper.

## Reproduction

```bash
./scripts/reproduce.sh        # one-command reproduction: build + run + collect proofs
```

Supporting steps (`scripts/`):

- Fetch/verify SOSD datasets: `./scripts/download_sosd.sh books|fb|osm_cellids|wiki_ts|all`
  (resumable, MD5-verified; subsample with `scripts/subsample.py`).
- Correctness gate: `./build/epsdelta_correctness` (synthetic + SOSD files);
  must PASS before timing.
- Benchmarks: `./scripts/run_benchmarks.sh --fresh` (tuning seed 777 @10M
  prefixes, held-out seed 42 at full N, 7 reps, warmup 2, one dataset at a
  time).
- Tail latency: `./scripts/run_tail.sh --fresh` (per-query sampling at full
  deduped N, held-out seed 42, 100,000 oracle-verified samples per
  dataset/index/kind; one dataset per invocation to bound RAM). Writes
  `results/tail_latency_raw.csv` (gitignored, ~219 MB) and
  `results/tail_metadata.jsonl`; run log at `artifacts/proofs/tail_run.log`.
  The harness verifies every sample against the `std::lower_bound` oracle
  before timing it and aborts on any mismatch.
- Analysis (order matters): `uv run python scripts/analyze.py` (summary,
  Wilcoxon + effect sizes, case studies, figures) then
  `uv run python scripts/tail_stats.py` (tail percentiles, proof, CDF figure,
  table) then `uv run python scripts/fill_macros.py` (paper macros). Together
  they regenerate `results/summary.csv`, `results/tail_latency_summary.csv`,
  proofs, `paper/tables/`, `paper/figures/`, and macros.

Hardware (full capture in `artifacts/proofs/machine_info.txt`): AMD Ryzen 7
7435HS (8 cores/16 threads, 16 MiB L3), 15 GiB RAM, Arch Linux:

```bash
lscpu; free -h   # full capture -> artifacts/proofs/machine_info.txt
```

## Results summary

Results in `results/benchmarks.csv` (1,568 rows; summaries in
`results/summary.csv`). Median held-out existing-query latency (ns/query) at
full deduped N, 7 reps: binary / RMI(B=16384) / PGM(eps=64) / TLX B+-tree:

| Dataset | Binary | RMI | PGM | TLX | PGM speedup vs binary (Wilcoxon) |
|---|---|---|---|---|---|
| books (200M) | 421.9 | 351.9 | **232.1** | 701.8 | 1.82x, W=0, p=0.0156 |
| fb (200M) | 420.7 | 550.5 | **320.0** | 702.6 | 1.32x, W=0, p=0.0156 |
| osm_cellids (200M) | 436.7 | 565.6 | **314.8** | 702.8 | 1.40x, W=0, p=0.0156 |
| wiki_ts (90.4M deduped) | 386.6 | **298.8** | 321.5 | 845.0 | 1.20x, W=2, p=0.0469 (RMI 1.30x here) |

Index-only memory at those configs: PGM 0.19-8.51 MB (dataset-dependent),
RMI fixed 1.31 MB, TLX index-only 10.5625 B/key (955 MB @90.4M / 2,112 MB
@200M; pair slots + node slack). Build medians: binary copy 90-199 ms, PGM
353-787 ms, RMI 1753-3808 ms (slowest), TLX bulk-load 1284-2488 ms. PGM
break-even vs binary: 2.23M-5.91M queries. Tuning knees (10M prefixes,
largest-eps-within-10% rule): PGM eps=64 (books) / 16 (others), RMI B=1024
(books) / 16384 (fb/osm/wiki_ts). Full tables: `paper/tables/`, figures:
`paper/figures/`, proofs: `PROOFS.md`. A first interfered run is preserved
(labelled) under `artifacts/proofs/run1_interfered/`; rankings unchanged.

### Per-query tail latency (isolated timing)

The batch numbers above are batch means (100,000-query batches, 7 reps). The
isolated per-query protocol (`scripts/run_tail.sh`) uses the same held-out
query sets, 100,000 samples per (dataset, index, kind), and every sample is
verified against the `std::lower_bound` oracle before it is timed
(0 mismatches; receipt in `artifacts/proofs/tail_latency.json`). Timing uses
`lfence+rdtsc` with per-invocation TSC calibration (measured null-loop
overhead 29.9-30.8 ns, identical for all methods). Receipts:
`results/tail_latency_summary.csv` (exact percentiles) and
`paper/tables/tail_latency.tex` / `paper/figures/tail_cdf.pdf`. Headlines:

- Isolated timing widens the learned margin and can reverse rankings. Binary
  search's dependent-load chain overlaps consecutive queries in the batch loop,
  so its batch mean understates isolated latency most (per-query-mean /
  batch-median cross-check ratios 1.47-1.70 for binary vs 0.81-1.16 for PGM).
  On books, PGM p50 is 241.2 ns vs binary 663.3 ns (p50 speedup 2.75x, vs the
  batch 1.82x), and even PGM's p99 (592.9 ns) stays below binary's p50.
- The RMI-vs-binary ordering reverses on fb/osm_cellids under isolated timing
  (RMI p50 571.3 vs binary 651.5 on fb; 589.6 vs 659.5 on osm), where the
  batch protocol had RMI slower. A controlled three-shape check on the same
  build, query set, and oracle-verified warmup (`src/tail_verify.cpp`;
  receipts `artifacts/proofs/tail_reversal_verify.log` and
  `results/tail_reversal_verify.json`) confirms the reversal is not an lfence
  or warming artifact: it persists with plain rdtsc (no fence), the constant
  timer overhead is smaller than the gap, and binary search's
  serialized-over-batch ratio is far larger than RMI's (cross-query overlap
  removed by serialization). Both views are reported; the batch view is the
  conservative one for RMI.
- PGM pays for its guarantee in the tails: its p99/p50 ratio is the largest of
  the four methods on every dataset (2.34-2.56), the epsilon-window fallback
  producing rare slow queries.
- The wiki_ts PGM/B+-tree batch medians carried the widest IQRs of the full-N
  run (37-110 ns); isolated timing lands below those batch medians, consistent
  with run-time noise in the batch protocol (cross-check ratios and note in
  `tail_latency.json`).

## Artifact inventory

Every number in the paper and this README is generated programmatically from
the artifacts below (no manual transcription). `PROOFS.md` is the master index;
the paper's Appendix A repeats a condensed inventory.

Raw receipts (committed unless noted):

- `results/benchmarks.csv`: 7-repetition batch benchmark rows (1,568 rows).
- `results/tail_metadata.jsonl`: per-group tail calibration, build ms,
  oracle-gate result (32 groups).
- `results/tail_latency_raw.csv`: per-query tail samples (~3.2M rows,
  ~219 MB). Gitignored; regenerated deterministically by `scripts/run_tail.sh`
  (fixed seed + query generator).
- `artifacts/proofs/tail_run.log`: tail-run stdout (calibration lines,
  per-group completions).
- `results/tail_reversal_verify.json` + `artifacts/proofs/tail_reversal_verify.log`:
  controlled three-shape check (serialized lfence+rdtsc, serialized plain
  rdtsc, pipelined batch) of binary vs RMI on fb/osm_cellids
  (`./build/epsdelta_tail_verify --files ...`; source `src/tail_verify.cpp`).
- `artifacts/proofs/correctness_test.log`, `machine_info.txt`,
  `reproduce_run.log`, `sosd_provenance.md`, `run1_interfered/`: correctness
  gate, environment, reproduction log, data provenance, preserved interfered
  run.

Derived summaries and proofs:

- `results/summary.csv`: per-group median/IQR/min/max (`scripts/analyze.py`).
- `results/tail_latency_summary.csv`: exact tail percentiles + batch
  cross-check (`scripts/tail_stats.py`).
- `artifacts/proofs/wilcoxon_stats.csv`: paired Wilcoxon + effect sizes
  (median speedup, rank-biserial r, median paired difference)
  (`scripts/analyze.py`).
- `artifacts/proofs/scaling_fits.json`, `case_studies.json`,
  `tail_latency.json`: scaling fits, break-even/worst-bucket case studies, tail
  protocol receipt.

Paper outputs (all generated, vector):

- `paper/tables/{main_results,ablation_pgm,ablation_rmi,tail_latency}.tex`.
- `paper/figures/{scaling,pareto,pareto_sweep,break_even_curves,ablation_pgm,ablation_rmi,latency_by_dataset,tail_cdf}.pdf`.
- `paper/main.pdf`: compiled LIPIcs manuscript (zero errors, zero undefined
  references/citations, zero overfull hboxes).

Regenerate everything with `./scripts/reproduce.sh`.

## Paper

- `paper/main.tex`: the LIPIcs manuscript (build via
  `cd paper && latexmk -pdf main.tex`).
- `paper/main.pdf`: compiled manuscript.
- `paper/figures/tables`: generated tables and figures referenced by the paper.
- `PROOFS.md`: master index mapping each requirement to its proof file under
  `artifacts/proofs/`.

## Citation

If you use this benchmark or the results, please cite:

```bibtex
@misc{epsdelta2026,
  title  = {Epsilon Delta: Learned Indexes vs. Classic Search on Real Key Distributions},
  author = {Salahi, Mohamed Abdullah and Abo El-Magd, Essam Mohamed and Shahata, Yousef Mohamed Ibrahim},
  year   = {2026},
  note   = {Software and experimental artifacts, https://github.com/Sifr-Dev/epsdelta}
}
```

## License

This project's own code, text, and figures are released under the MIT
License (see `LICENSE`). Upstream components retain their own licenses: LIPIcs
template LPPL + CC-BY (`paper/LICENSE.md`), PGM-index and TLX under their
upstream licenses, SOSD data CC0 (Harvard Dataverse).
