# Falsification receipts

Everything here was written by the committed harnesses (`epsdelta_frontier`,
`epsdelta_frontier_kernels`) or by `scripts/falsify_skew.cpp`, inside the
exclusive measurement lock, at git 30c2fc1 (branch `frontier/falsify`). The
write-up is `docs/frontier_falsification.md`; the analysis that turns these
receipts into the tables is `scripts/falsify_analyze.py`, and its machine-readable
output is in `analysis/`.

Naming: `<window>_<arm>_<dataset>_<n>[<variant>].json`.

| prefix | what |
| --- | --- |
| `w0_validation_*` | driver-versus-harness parity check on the same window |
| `val_*` | the two receipts of that parity check |
| `a1..a5_<dataset>_n50m.*` | C1 and C4 at n=50M, four datasets, five windows, shuffled k order; index order forward in a1/a3/a5 and reversed in a2/a4 |
| `b1..b5_fb_nfull.*` | C1 full N and C2: fb at n=200M, five windows (b5 was rerun after 12 noisy groups; the file holds the clean run) |
| `b6_osm_cellids_nfull.*` | C1 full N on osm_cellids, one window |
| `c1..c5_fb_fulln_eps{256,64}_r{1,2}.*` | C3: kernels CLI, fb at n=200M, eps 256 and 64 interleaved A/B/A/B inside each window, five windows |
| `d1_fb_n<N>.*` | C4 size scaling: n = 100k, 1M, 4M, 16M, 50M |
| `e1_warm_driver_*`, `e1_cold_driver_*`, `e1_coldstart_harness_*` | cold versus warm caches |
| `f1,f2_fb_n50m_<dist>.*` | query skew (uniform, Zipf 0.99, Zipf 0.7, 1 percent hot set, spread hot set), driver |
| `g1_gap*` | worst-case-gap synthetic dataset (see `scripts/falsify_gen.py`), harness and driver |
| `h_thp_{always,always2,always3,never,never2}_*` | C4 mechanism: perf counters plus the same sweep at 2MB and 4KB pages; `_perf_` receipts hold the DTLB counters, `_sweep_` receipts the ratio curves |
| `o1_oracle_*` | the dedicated large oracle window (harness, kernels `--verify-only`, driver) |
| `analysis/*.json` | per-window paired ratios and their cross-window median/IQR, produced by `scripts/falsify_analyze.py` |
| `windows/*.json`, `windows/*.log` | one receipt and one verbatim log per lock window: governor, EPP, loadavg, frequency, top CPU consumers, every command and its exit status |

Two window receipts (`c4`, `c5` first attempts) record `rc: 3` and are the
quiet-host gate refusing to time; those attempts produced no usable receipt and
were rerun. No receipt quoted in the write-up has `valid: false` or a `noisy`
group.
