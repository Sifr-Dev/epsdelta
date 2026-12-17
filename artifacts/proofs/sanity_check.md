# Literature sanity check — published SOSD / PGM-index / RMI numbers vs. our hardware

Status: **complete** — published column from primary sources (§2) and our measured column filled from the clean benchmark run (results/summary.csv, seed-42 held-out, full deduped N; see §5).
This file is structured so the main agent can fill in our measured values
*after* benchmarks run (`results/summary.csv`) without touching the
published numbers. No number below was recalled from memory or extrapolated:
every published value was read from the publisher/arXiv PDF listed in §1,
and the exact table/figure/section is given for each row. Units are quoted
**as printed** (`MB` vs `MiB` vs `KiB` differ between papers — never silently
converted). Where a paper reports a value only as a plotted curve, the row
says so and gives no invented point value.

- Written: 2026-12-14 (host clock).
- Rule (from `PROOFS.md`): a claim citing this file as "sanity checked"
  requires the matching row in §5 (our measured values) to be filled from a
  logged run (§5).

## 1. Sources actually verified (primary PDFs read in full text)

| Short name used below | Paper (verified bibliographic record) | Primary URL read | Version read |
|---|---|---|---|
| SOSD'21 | Marcus et al., "Benchmarking Learned Indexes", PVLDB 14(1):1–13, 2021, doi:10.14778/3421424.3421425 | https://www.vldb.org/pvldb/vol14/p1-marcus.pdf | Publisher PDF, 13 pp. (journal pagination 1–13) |
| PGM'20 | Ferragina & Vinciguerra, "The PGM-index: a Fully-Dynamic Compressed Learned Index with Provable Worst-Case Bounds", PVLDB 13(8):1162–1175, 2020, doi:10.14778/3389133.3389135 | https://www.vldb.org/pvldb/vol13/p1162-ferragina.pdf | Publisher PDF, 14 pp. (journal pagination 1162–1175) |
| RMI'18 | Kraska et al., "The Case for Learned Index Structures", SIGMOD '18, pp. 489–504, doi:10.1145/3183713.3196909 | https://arxiv.org/abs/1712.01208 ; PDF https://arxiv.org/pdf/1712.01208 ; HTML https://arxiv.org/html/1712.01208v3 | arXiv:1712.01208v3 (30 Apr 2018). Page citations below are **arXiv v3 pagination**, which need not match the ACM SIGMOD pagination. |
| RMI-MLSys'18 (hardware note only) | Kraska et al., "Learned Index Structures", MLSys 2018 workshop companion (2 pp.) — a *different* publication from RMI'18 | https://mlsys.org/Conferences/doc/2018/43.pdf | Used **only** for the hardware note in §1.1; its Figure 2 numbers duplicate RMI'18 Figure 4's Log-Normal column and are not cited separately. |

Download SHA-256 of the copies read for this file (provenance of the text
extraction; the URLs above are the citable sources):
`marcus2021_sosd.pdf df93c766d426b5dc7d7d95c4ba5ce90b70af0565c8cf71109be6790328b99cbf`,
`ferragina2020_pgm.pdf 2b1f8d63d637ef0347f27a84039ca152cc1383675925988490a854eca6bff6b8`,
`kraska2018_rmi.pdf 392f604ddcdf26dc4905fc7649dc6e68aa843d50cddcc4fcb5f1b0eed23679a0`,
`kraska2018_mlsys.pdf 929bb79c34a6e222d8582189afa9d9785ad01a2b54a9eaa43091c9c74f20ee13`.

Note on versions not mixed in: a 2019 SOSD workshop version exists
(arXiv:1911.13014, "SOSD: A Benchmark for Learned Indexes") with its own
result tables. Its numbers differ from PVLDB'21 Table 2 and were **not**
extracted here; do not mix the two SOSD tables in the paper.

### 1.1 Hardware stated in each paper (exact quotations/paraphrases)

| Paper | Hardware as stated in the paper | Location |
|---|---|---|
| SOSD'21 | "Experiments are conducted on a machine with 256 GB of RAM and an Intel(R) Xeon(R) Gold 6230 CPU @ 2.10GHz." (§4.1). For multithreading: "Our test CPU had 20 physical cores (40 with hyperthreading)" (§4.5). No cache sizes stated. | p.5 (§4.1); p.11 (§4.5) |
| PGM'20 | "on a machine with a 2.3 GHz Intel Xeon Gold and 192 GiB memory" (no model number, no core count stated). C++ implementation, authors' code from github.com/gvinciguerra/PGM-index. | §7, journal p.1169 |
| RMI'18 (arXiv v3) | **No experimental CPU model, clock, or RAM size is stated.** Full-text search of the arXiv v3 PDF/HTML finds no "Intel-E5", no GHz figure for the experiments, and no RAM size; Appendix C says "the same hardware as before" without any antecedent specification in the paper. (The only Xeon mention is a Xeon Phi *reference* in the bibliography.) | §3.7 (pp.10–12), App. C (arXiv p.28) |
| RMI-MLSys'18 (separate companion) | "We evaluated the indexes on an Intel-E5 CPU with 32GB RAM without a GPU/TPU." (no E5 model number/clock). **Do not attribute this to the SIGMOD paper**; it is recorded here only because it is the closest primary statement by the same authors. | §2.3 text beside Figure 2, p.2 |

### 1.2 Dataset-name mapping (paper name ↔ this repo's SOSD filename)

SOSD'21 §4.1.2 (pp.5–6): every dataset is 200M unsigned 64-bit keys, with
random 8-byte payloads and 10M random lookup keys per dataset. The paper's
names and descriptions map to this repo's Dataverse filenames
(`artifacts/proofs/sosd_provenance.md` §1) as follows:

| SOSD'21 name | Paper's description (§4.1.2) | This repo |
|---|---|---|
| `amzn` | book popularity data from Amazon | `books` |
| `face` | randomly sampled Facebook user IDs | `fb` |
| `osm` | cell IDs from Open Street Map | `osm_cellids` |
| `wiki` | timestamps of edits from Wikipedia | `wiki_ts` |

**Important correction to a common assumption:** SOSD'21 does *not* publish
a latency/memory table per dataset for books/fb/osm/wiki. Per-dataset
results are plotted as latency-vs-size curves (Figure 7, p.7; axes: lookup
time ns vs size MB, black line = binary search at size 0). The only
per-method numeric latency+memory table is Table 2 (§2.1 below), and it is
for a **32-bit** `amzn` variant. Per-dataset curve points are therefore
recorded here as "figure only — no point value extracted" (§6), not invented.

## 2. Published numbers — main comparison table

Hardware column abbreviations: `X6230` = Intel Xeon Gold 6230 @ 2.10 GHz,
256 GB RAM (SOSD'21 §4.1); `XG2.3` = 2.3 GHz Intel Xeon Gold, 192 GiB (PGM'20
§7); `n/s` = not stated in that paper (§1.1). "Index memory" is the index
structure size as reported by the paper (binary search = 0.0 MB where the
paper lists it); it does not include the sorted data array unless the paper
says so.

### 2.1 SOSD'21 Table 2 — fastest variant per index, `amzn` (our `books`), 32-bit keys

Source: SOSD'21 Table 2, p.7, introduced in §4.2.2 text (p.7): the table
lists "the best-performing (and thus often largest) variant of each index
structure … for a 32-bit version of the amzn dataset (results similar for
others)"; footnote 3: the SIMD Cuckoo implementation only supports 32-bit
keys. SOSD'21 §4.2.2 also states (p.7) that for learned structures 32-bit
performance is "nearly identical" to 64-bit, but that prose claim is not a
substitute for the table — cite Table 2 as 32-bit `amzn` only.

| source | dataset | method | published latency | published memory | published hardware |
|---|---|---|---|---|---|
| SOSD'21 Tbl.2, p.7 | amzn-32 (`books`32) | PGM (fastest variant) | 326.48 ns | 14.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | RadixSpline RS (fastest variant) | 266.58 ns | 4.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | RMI (fastest variant) | 180.90 ns | 48.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | BTree (fastest variant) | 482.11 ns | 166.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | IBTree (fastest variant) | 446.55 ns | 9.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | FAST (fastest variant) | 435.33 ns | 102.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | BS binary search | 741.69 ns | 0.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | CuckooMap (hashing, for reference) | 114.50 ns | 1541.0 MB | X6230 |
| SOSD'21 Tbl.2, p.7 | amzn-32 | RobinHash (hashing, for reference) | 93.69 ns | 6144.0 MB | X6230 |

Prose cross-check on the same page: CuckooMap "114ns … compared to the
180ns provided by the RMI, but CuckooMap uses over 1GB of memory, whereas
the RMI uses only 48MB" (§4.2.2 text, p.7) — consistent with Table 2 rounded.

### 2.2 SOSD'21 prose numbers at fixed size / fixed error (`amzn`, 200M keys)

Source: §4.3 text discussing Figure 12, p.9. These are rounded values read
off the stated condition (size = 1 MB, or log2 error = 7) and quoted in the
prose there; they are not a table.

| source | dataset | method / condition | published latency | published memory | published hardware |
|---|---|---|---|---|---|
| SOSD'21 §4.3, p.9 | amzn | RMI at index size 1 MB | 220 ns | 1 MB (condition) | X6230 |
| SOSD'21 §4.3, p.9 | amzn | BTree at index size 1 MB | 650 ns | 1 MB (condition) | X6230 |
| SOSD'21 §4.3, p.9 | amzn | RMI at log2 error 7 | 250 ns | — (not stated) | X6230 |
| SOSD'21 §4.3, p.9 | amzn | PGM at log2 error 7 | 480 ns | — (not stated) | X6230 |

Other SOSD'21 quantitative prose worth a sanity trace (not latency/memory
rows): learned structures Pareto-optimal on `amzn`/`wiki` up to 100 MB and
throughout on `face`, but fail to beat RBS on `osm` at nearly any size
(§4.2, p.6); largest `amzn` ART ≈ 1 GB was *slower* than a 100 MB ART
(§4.2, p.6); PGM significantly worse than RMI on 3 of 4 datasets, slightly
worse on `osm` (§4.2 "Performance of PGM", p.6 — authors attribute the flip
vs. PGM'20 to RMI implementation optimizations, fn.2, p.6); warm-cache
tight loop gain 2×–2.5× for all five structures tested (§4.4.1, p.10);
memory fence ≈ 50% slowdown for RMI and RS, BTree/FAST/PGM almost
unaffected (§4.4.2/Figure 15, p.10); single-threaded build times for the
fastest variants on the largest `amzn` size in Figure 17 (800M keys):
RMI 80 s, PGM 38 s, RS 20 s (§4.6, p.12).

### 2.3 RMI'18 Figure 4 — 2-stage RMI vs B-tree (headline rows; full table in §3.1)

Source: RMI'18 Figure 4 table, arXiv p.10; experiment described §3.7.1
(arXiv pp.10–11): Weblogs = 200M unique request timestamps; Maps =
longitude of ≈200M features; Lognormal = synthetic 190M unique values
(log-normal μ=0, σ=2, scaled to integers ≤1B); B-tree baselines: 64-bit
keys + 64-bit payload, dense pages (fill factor 100%); page size = keys per
page. Figure 4 columns per dataset: Size (MB), Lookup (ns), Model (ns);
lookup speedup/size ratios in the paper are vs. B-tree page size 128.
Hardware: **n/s in RMI'18** (§1.1).

| source | dataset | method | published latency (lookup) | published memory (index size) | published hardware |
|---|---|---|---|---|---|
| RMI'18 Fig.4, p.10 | Map | B-tree page size 128 (reference) | 265 ns | 13.11 MB | n/s |
| RMI'18 Fig.4, p.10 | Map | Learned 2-stage RMI, 100k 2nd-stage models | 82 ns | 1.53 MB | n/s |
| RMI'18 Fig.4, p.10 | Web | B-tree page size 128 (reference) | 260 ns | 12.98 MB | n/s |
| RMI'18 Fig.4, p.10 | Web | Learned 2-stage RMI, 100k 2nd-stage models | 144 ns | 1.53 MB | n/s |
| RMI'18 Fig.4, p.10 | Log-Normal | B-tree page size 128 (reference) | 263 ns | 12.46 MB | n/s |
| RMI'18 Fig.4, p.10 | Log-Normal | Learned 2-stage RMI, 100k 2nd-stage models | 152 ns | 1.53 MB | n/s |

Prose summary (§3.7.1, arXiv p.11): learned index "up to 1.5−3× faster
while being up to two orders-of-magnitude smaller" than the B-tree;
abstract: "outperform cache-optimized B-Trees by up to 70% in speed while
saving an order-of-magnitude in memory".

### 2.4 RMI'18 other numeric results (integer datasets)

| source | dataset | method | published latency | published memory | published hardware |
|---|---|---|---|---|---|
| RMI'18 Fig.5, arXiv p.12 | Lognormal (8-byte pointer payload) | Lookup Table (3-stage, AVX scan) | 199 ns | 16.3 MB | n/s |
| RMI'18 Fig.5, arXiv p.12 | Lognormal | FAST w/ AVX search | 189 ns | 1024 MB | n/s |
| RMI'18 Fig.5, arXiv p.12 | Lognormal | Fixed-size B-tree w/ interpolation search | 280 ns | 1.5 MB | n/s |
| RMI'18 Fig.5, arXiv p.12 | Lognormal | Multivariate learned index (2-stage RMI, outside LIF framework) | 105 ns | 1.5 MB | n/s |
| RMI'18 §2.3, arXiv p.6 | Weblogs timestamps, 200M | Naïve 2-layer NN (32/layer, TensorFlow+Python front-end), model execution only, excl. search | ≈80,000 ns (≈1250 predictions/s) | — | n/s |
| RMI'18 §2.3, arXiv p.6 | same | B-tree traversal (comparison point) | ≈300 ns | — | n/s |
| RMI'18 §2.3, arXiv p.6 | same | Binary search over entire data (comparison point) | ≈900 ns | — (plain array) | n/s |
| RMI'18 §3.1, arXiv p.6 | — | Simple-model execution via LIF codegen ("on the order of") | ≈30 ns | — | n/s |

Figure 5 column mapping is confirmed by the surrounding text (arXiv p.11):
FAST is the 1024 MB entry because of its power-of-2 alignment; the
fixed-size B-tree was built to 1.5 MB "similar to our learned model".

### 2.5 PGM'20 — headline latency/memory relationships (Web logs)

Source: PGM'20 §7–§7.2, journal pp.1169–1171. §7.2 experiment (p.1170):
Web logs dataset (about 715M requests, §7 p.1169) loaded as contiguous
8-byte integer keys with 128-byte payload; slopes/intercepts stored as
doubles; each index presented with 10M randomly generated queries.
Individual (ε, latency) points in Figures 4–5 are **curve-only** (Fig.4
axes: time 700–1000 ns vs index size 0–10 MiB; Fig.5 axes: time
600–1800 ns) — no point values were extracted from the curves (§6). The
text states exact matched-performance space figures instead:

| source | dataset | method | published latency | published memory | published hardware |
|---|---|---|---|---|---|
| PGM'20 §7.2, pp.1170–1171 | Web logs (715M, 8B keys + 128B payload) | PGM◦REC, ε=128 — "matched" fastest CSS-tree | matched CSS-tree (no ns value in text; Fig.5 curve only) | 4 MiB (82.7× less space than the CSS-tree in the next row) | XG2.3 |
| PGM'20 §7.2, p.1170 | Web logs | CSS-tree, page size 128 B (fastest CSS-tree) | matched by PGM◦REC ε=128 above | 341 MiB | XG2.3 |
| PGM'20 §7.2, p.1171 | Web logs | PGM◦REC, ε=4096 — "matched" fastest B+-tree | matched B+-tree (no ns value in text; Fig.5 curve only) | 87 KiB ("four orders of magnitude less space" than the B+-tree in the next row) | XG2.3 |
| PGM'20 §7.2, p.1171 | Web logs | B+-tree, page size 256 B (fastest B+-tree) | matched by PGM◦REC ε=4096 above | 874 MiB | XG2.3 |
| PGM'20 §7.2, p.1171 | Web logs | PGM construction time (matching CSS-tree performance) | build 2.1 s (CSS-tree 1.2 s; "0.9 seconds more") | — | XG2.3 |
| PGM'20 §7.2, p.1171 | Web logs | RMI (2-stage, second-stage size as in Fig.5) construction | build 30.4 s (PGM 2.1 s, "14.5× less"; Fig.5 paragraph rounds this to "15× more") | — | XG2.3 |
| PGM'20 §7.2, p.1171 | Web logs | PGM MAE, ε=512 (≈32K segments) | MAE 226±139 | — | XG2.3 |
| PGM'20 §7.2, p.1171 | Web logs | RMI MAE, same # of 2nd-stage models as PGM ε=512 | MAE 892±3729 (printed "(3.9×± 26.8× more)") | — | XG2.3 |

PGM'20 §7.2 qualitative claims to sanity-check direction against (p.1171):
PGM◦REC dominates PGM◦CSS for ε ≤ 256 and beats PGM◦BIN; for ε > 256 all
three variants behaved similarly "because all indexes were so small that
they fit into the L2 cache"; FAQ/abstract-scale claim: space footprint up
to 75% lower than FITing-tree (see §3.2).

### 2.6 PGM'20 dynamic and compressed variants (relative numbers as printed)

Dynamic experiment (§7.3, pp.1171–1172): synthetic 10^9 unique 8-byte keys
from u(0,10^12) with 8-byte values, random batch of 10M operations, Dynamic
PGM ε=64 vs B+-trees. Compressed experiment (§7.4, Table 4, p.1173):
space/time are *relative to the uncompressed PGM-index* at the same ε.

| source | dataset | method | published latency | published memory | published hardware |
|---|---|---|---|---|---|
| PGM'20 §7.3/Fig.6, pp.1171–1172 | Synthetic 1e9 keys (dynamic mix) | Dynamic PGM ε=64 | 13–71% lower latency than B+-tree for vast majority of query frequencies; slower only at freq. 0.8 (1.0% slower) and 0.9 (15.2% slower) vs best B+-tree (512 B pages) | 1.38 MiB (average over 11 query frequencies) | XG2.3 |
| PGM'20 §7.3, p.1172 | same | B+-tree 128 B pages | reference for above | 5.26 GiB (3890.8× Dynamic PGM) | XG2.3 |
| PGM'20 §7.3, p.1172 | same | B+-tree 256 B pages | reference | 2.77 GiB (2050.6×) | XG2.3 |
| PGM'20 §7.3, p.1172 | same | B+-tree 512 B pages | reference | 1.54 GiB (1140.2×) | XG2.3 |
| PGM'20 §7.3, p.1172 | same | B+-tree 1024 B pages | reference | 0.83 GiB (611.1×) | XG2.3 |
| PGM'20 Table 4, p.1173 | (dataset not restated in Table 4 caption — see §6) | Compressed PGM, ε=64 | 13.7% slower than PGM | 52.2% space saving vs PGM | XG2.3 |
| PGM'20 Table 4, p.1173 | same | Compressed PGM, ε=128 | 22.6% slower | 50.8% saving | XG2.3 |
| PGM'20 Table 4, p.1173 | same | Compressed PGM, ε=256 | 24.5% slower | 48.5% saving | XG2.3 |
| PGM'20 Table 4, p.1173 | same | Compressed PGM, ε=512 | 15.1% slower | 46.0% saving | XG2.3 |
| PGM'20 Table 4, p.1173 | same | Compressed PGM, ε=1024 | 11.7% slower | 41.5% saving | XG2.3 |
| PGM'20 Table 4, p.1173 | same | Compressed PGM, ε=2048 | 9.9% slower | 35.5% saving | XG2.3 |

Multicriteria solver examples (§7.5, pp.1172–1173) — these are *solver
targets*, not measured mean latencies; do not enter them as measured rows:
Web logs min-time fitting L2 cache of 1 MiB → ε=393 (10 iterations, 19 s,
power-law 46032135·ε^−1.16, MSE ≤ 4.8% on ε∈[8,1024]); Longitude min-time
fitting L1 cache of 32 KiB → ε=1050 (14 iterations, 9 s); IoT min-space
"answers any query in less than 500 ns" → ε=432, 74.55 KiB (9 iterations,
6 s); Web logs min-space "less than 800 ns" → ε=1217, 280.05 KiB
(8 iterations, 17 s).

Optimal PLA build times at ε=8 (§7.1, p.1170): Web logs 2.59 s;
Longitude < 1 s; IoT < 1 s.

## 3. Full extracted tables (for fill-in comparisons, not headline claims)

### 3.1 RMI'18 Figure 4 complete (arXiv p.10)

Per dataset: Size (MB) / Lookup (ns) / Model (ns). B-tree page size = keys
per page. Learned rows: 2-stage RMI with that many 2nd-stage models.

| config | Map size | Map lookup | Map model | Web size | Web lookup | Web model | LogNorm size | LogNorm lookup | LogNorm model |
|---|---|---|---|---|---|---|---|---|---|
| B-tree ps 32 | 52.45 MB | 274 ns | 198 ns | 51.93 MB | 276 ns | 201 ns | 49.83 MB | 274 ns | 198 ns |
| B-tree ps 64 | 26.23 MB | 277 ns | 172 ns | 25.97 MB | 274 ns | 171 ns | 24.92 MB | 274 ns | 169 ns |
| B-tree ps 128 | 13.11 MB | 265 ns | 134 ns | 12.98 MB | 260 ns | 132 ns | 12.46 MB | 263 ns | 131 ns |
| B-tree ps 256 | 6.56 MB | 267 ns | 114 ns | 6.49 MB | 266 ns | 114 ns | 6.23 MB | 271 ns | 117 ns |
| B-tree ps 512 | 3.28 MB | 286 ns | 101 ns | 3.25 MB | 291 ns | 100 ns | 3.11 MB | 293 ns | 101 ns |
| Learned 10k | 0.15 MB | 98 ns | 31 ns | 0.15 MB | 222 ns | 29 ns | 0.15 MB | 178 ns | 26 ns |
| Learned 50k | 0.76 MB | 85 ns | 39 ns | 0.76 MB | 162 ns | 36 ns | 0.76 MB | 162 ns | 35 ns |
| Learned 100k | 1.53 MB | 82 ns | 41 ns | 1.53 MB | 144 ns | 39 ns | 1.53 MB | 152 ns | 36 ns |
| Learned 200k | 3.05 MB | 86 ns | 50 ns | 3.05 MB | 126 ns | 41 ns | 3.05 MB | 146 ns | 40 ns |

### 3.2 PGM'20 Table 2 complete for the three real-world datasets (journal p.1170)

Values are **% space saving of PGM-index vs FITing-tree** (relative change
in number of segments, §7.1 text p.1170) — not absolute bytes, and not
latency. Synthetic rows (1e9 keys) omitted here; paper states synthetic
improvements ranged 20%–75%, real-world 30%–63% (Table 2 caption).

| dataset (n) | ε=8 | 16 | 32 | 64 | 128 | 256 | 512 | 1024 | 2048 | 4096 | 8192 | 16384 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Weblogs (~715M) | 40.1% | 45.7% | 49.8% | 52.7% | 54.3% | 54.3% | 53.7% | 51.0% | 46.1% | 46.1% | 44.7% | 35.1% |
| Longitude (~166M) | 59.3% | 63.3% | 62.2% | 56.2% | 49.9% | 45.8% | 43.4% | 40.6% | 38.4% | 38.8% | 38.0% | 39.0% |
| IoT (~26M) | 46.1% | 48.5% | 50.7% | 47.9% | 46.8% | 41.0% | 37.7% | 44.0% | 43.4% | 34.7% | 30.3% | 58.3% |

PGM'20 Table 3 (p.1173, slope-compression reduction in distinct slopes, %):
Weblogs ε=8/32/128/512/2048: 99.9/99.5/96.9/85.7/56.6; Longitude:
99.2/89.0/52.6/12.8/1.3; IoT: 98.4/93.2/80.7/68.0/54.4. Figure 3 (p.1170,
curve only): segment ratio m/n falls from ≥2 orders of magnitude below n
at ε=8 to five orders at large ε — no point values extracted.

### 3.3 Deliberately excluded from the main table (searched, out of scope)

- RMI'18 Figure 6 string dataset (10M document-ids, B-tree vs learned/
  hybrid, e.g. biased-binary 1102 ns vs biased-quaternary 658 ns search
  time in §3.7.2 prose, arXiv p.12): different key type; our benchmarks are
  integer SOSD keys. Recorded here so the exclusion is auditable.
- RMI'18 Appendix B/C hash-map tables (Fig.11, Table 1, arXiv pp.27–28:
  point lookups, ~31–90 ns): point-index/hash setting, not lower_bound
  over a sorted array; excluded.
- SOSD'21 Figure 8 (string indexes FST/Wormhole on integer datasets) and
  Figure 7/9/10/12 curves: curve-only or out of scope; see §6.
- PGM'20 Table 1 (p.1167): asymptotic RAM/EM complexity bounds, not
  measured latencies/bytes; excluded (theory, not benchmarks).

## 4. Our hardware scaling expectation (qualitative — no results claimed)

Our machine (task-supplied spec, to be confirmed against
`artifacts/proofs/machine_info.txt` / `lscpu` before the paper cites it):
AMD Ryzen 7 7435HS — L1d 32 KiB/core, L2 512 KiB/core, L3 16 MiB shared,
~4.5 GHz boost. (`lscpu` on this host confirms the model name and
L1d 256 KiB/8 instances, L2 4 MiB/8 instances, L3 16 MiB, 8 cores/16
threads; the boost figure is as supplied and should be re-read from
`machine_info.txt`.)

Why constant factors will differ from the published machines — directions
only, no predicted numbers:

- **Clock / IPC (compute-bound parts).** Our boost clock is roughly twice
  the nominal 2.10/2.3 GHz of the SOSD'21/PGM'20 Xeons, and the micro-
  architecture generation differs. Instruction-execution time (model
  inference arithmetic) should therefore not be expected to match either
  paper's ns values even at equal instruction counts. But lookups in all
  three papers are substantially *latency*-bound, not pure-compute-bound:
  SOSD'21's regression (§4.3, p.9) found cache misses, branch misses and
  instruction count jointly explain 95% of variance (R²=0.955), with cache
  misses the largest standardized coefficient (0.85, vs instructions 0.50,
  branch misses −0.28 — coefficients are descriptive of their setup, not
  hardware constants). So a ~2× clock ratio must **not** be read as an
  expected ~2× latency ratio.
- **Cache sizes shift the crossovers.** Whether an index "fits in cache"
  is a threshold effect, and the thresholds move with cache size: PGM'20
  (§7.2, p.1171) attributes the flattening of its variants at ε>256 to
  indexes fitting in L2, and its multicriteria examples target an L2 of
  1 MiB / L1 of 32 KiB (p.1173); SOSD'21 (§4.4.1, p.10) finds cold-cache
  learned variants still beat warm B-tree only below ~1 MB index size.
  Our per-core L1d/L2 and shared L3 differ from both server parts (whose
  cache sizes SOSD'21/PGM'20 do not state — do not fill them in from
  memory), so crossover sizes — e.g. where PGM variants converge, where
  binary search vs learned flips on `osm_cellids` — should be expected at
  *different* sizes, not different only by a constant factor.
- **Memory latency/bandwidth (miss cost).** The last-mile search and any
  layer traversal that misses cache pay the miss latency, which is set by
  the memory subsystem (channels, DIMM speed, topology), not by core
  clock. A laptop-class dual-channel subsystem vs the papers' server
  machines (256 GB / 192 GiB configurations) will differ here in a way
  that does not scale with clock; single-query latency is latency-bound
  rather than bandwidth-bound, so miss *latency* is the relevant term.
  No memory-subsystem specification is claimed here — record it in
  `machine_info.txt` from the actual run machine.
- **Branch prediction / front-end.** Binary search and B-tree traversal
  are branch-heavy; RMI/PGM inference is arithmetic-heavier. Different
  predictors/front-ends across AMD Zen (7435HS) vs Intel Xeon change the
  *relative* penalty between branchy and branch-light methods, i.e. the
  method ranking's constant factors, not just all latencies uniformly
  (cf. SOSD'21 §4.4.2: a memory fence costs RMI/RS ≈50% but leaves
  BTree/FAST/PGM almost unaffected — published rankings are protocol-
  sensitive, so our harness protocol (fence or not, warmup, query order)
  must be recorded and matched in spirit before comparing).
- **What should transfer:** orders of magnitude (10^2 ns scale, not 10^4),
  *directions* (learned < binary search on learnable distributions;
  `osm` hardest; memory varies by orders of magnitude across methods and
  ε), and relative space ratios at fixed ε/bucket count. What should not
  be expected to transfer: exact ns, exact crossover sizes, exact
  speedups (e.g. RMI'18's "up to 70%", PGM'20's "13–71%").

## 5. Our measured values (filled from the v1.1.0 reproduce run, summary.csv)

Fill from `results/summary.csv` (generated by `scripts/analyze.py`;
median latency per query and `bytes_per_key` median per
(dataset × index × config) group — copy the exact column names/values from
that file, cite the run via `artifacts/proofs/reproduce_run.log` /
`machine_info.txt`, and mark each filled cell with its summary.csv
group key). Cells below are filled from that run; published numbers were NOT pasted into this table.

| index | dataset | latency ns/query (median) | memory bytes-per-key | source group key |
|---|---|---|---|---|
| binary search | books | 421.9 | 8.0000 (index-only 0.0000) | summary.csv books n=200000000 existing |
| binary search | fb | 420.7 | 8.0000 (0.0000) | fb n=200000000 existing |
| binary search | osm_cellids | 436.7 | 8.0000 (0.0000) | osm n=200000000 existing |
| binary search | wiki_ts | 386.6 | 8.0000 (0.0000) | wiki n=90437011 existing |
| B-tree (TLX btree_map) | books | 701.8 | 18.5625 (10.5625) | tlx_btree config |
| B-tree (TLX btree_map) | fb | 702.6 | 18.5625 (10.5625) | tlx_btree |
| B-tree (TLX btree_map) | osm_cellids | 702.8 | 18.5625 (10.5625) | tlx_btree |
| B-tree (TLX btree_map) | wiki_ts | 845.0 | 18.5625 (10.5625) | tlx_btree, n=90437011 |
| RMI (B=16384, binary last-mile) | books | 351.9 | 8.0066 (0.0066) | tuning knee B=1024; eval B=16384 |
| RMI (B=16384) | fb | 550.5 | 8.0066 (0.0066) | knee B=16384 |
| RMI (B=16384) | osm_cellids | 565.6 | 8.0066 (0.0066) | knee B=16384; max bucket err 90940 |
| RMI (B=16384) | wiki_ts | 298.8 | 8.0145 (0.0145) | knee B=16384 |
| PGM-index (eps=64) | books | 232.1 | 8.0065 (0.0065) | knee eps=64 (largest within 10%) |
| PGM-index (eps=64) | fb | 320.0 | 8.0426 (0.0426) | knee eps=16 |
| PGM-index (eps=64) | osm_cellids | 314.8 | 8.0269 (0.0269) | knee eps=16 |
| PGM-index (eps=64) | wiki_ts | 321.5 | 8.0021 (0.0021) | knee eps=16 |

Comparison anchors from §2 to fill against (copy-in aid only — these are
*published* values, already in §2; the rows above must come from our runs):
SOSD'21 Table 2 binary search 741.69 ns / BTree 482.11 ns / RMI 180.90 ns /
PGM 326.48 ns (32-bit `amzn`=`books`, Xeon Gold 6230); RMI'18 Fig.4 B-tree
128 ≈260–265 ns and learned-100k 82–152 ns (hardware n/s); PGM'20 has no
numeric ns table (curve-only Figs.4–5 + matched-performance space figures
4 MiB / 87 KiB on Web logs).

## 6. Agreement/disagreement analysis (completed against §5)

Bullet template — complete each bullet with our §5 values vs. the §2 anchor
named in it; record order-of-magnitude agreement (within 10× = same order;
outside 10× = investigate before claiming) and protocol differences:

- [x] **Binary search order of magnitude:** ours 386.6–436.7 ns vs SOSD'21 741.69 ns and RMI'18 ≈900 ns: same order (within ~2×), faster — expected: 64-bit keys at N=200M vs 32-bit amzn at larger N, Ryzen boost vs Xeon 2.1 GHz. No harness alarm. ours (§5) vs SOSD'21 Table 2
  741.69 ns (amzn-32, X6230) and RMI'18 §2.3 ≈900 ns (Weblogs, n/s).
  Agree within 10×? If not: check harness (fence/warmup/query mix), N, key
  width (32 vs 64) before concluding anything about hardware.
- [x] **B-tree vs binary search direction:** DISAGREES with SOSD'21 (BTree 482 < BS 742). Ours (fair (key,rank) btree_map, O(1) rank): TLX 701.8–845.0 ns is still 1.6–2.2× SLOWER than binary search on every dataset (speedups 0.46–0.62×, all p=0.0156), though clearly faster than the pre-audit wrapper, which paid an iterator-to-rank translation per query. Remaining gap is structural: 16-slot nodes, pointer chasing and an 18.56 B/key footprint vs an 8 B/key flat array; SOSD's BTree entries are rank-native optimized implementations with different node layouts. Direction disagreement persists but narrowed; it is an implementation/layout effect, not a B+-tree theorem. published: BTree faster than
  BS in SOSD'21 Table 2 (482.11 vs 741.69 ns, amzn-32). Ours: §5 B-tree vs
  binary search per dataset — same direction on which datasets?
- [x] **Learned vs B-tree:** PGM beats our TLX B-tree on all 4 datasets (direction agrees with SOSD/RMI'18). Vs binary search: PGM wins everywhere; RMI wins books/wiki_ts and loses fb/osm_cellids — qualitatively matching SOSD'21 'learned fails on osm' (ours also fails on fb for the textbook 2-stage linear RMI). published: learned wins
  on amzn/face/wiki, fails on osm (SOSD'21 §4.2, p.6); RMI'18 Fig.4 learned
  beats B-tree-128 on Map/Web/LogNormal. Ours on books/fb/osm_cellids/
  wiki_ts: which datasets agree, which flip (expected candidate:
  osm_cellids)? For any flip, state whether §4 cache/protocol effects
  explain it or it stands as a disagreement.
- [x] **PGM vs RMI ranking:** ours mostly sides with PGM'20 — PGM (eps=64) beats RMI (B=16384) on books/fb/osm (232.1<351.9, 320.0<550.5, 314.8<565.6 ns) but RMI edges PGM on wiki_ts in the reproduce run (298.8<321.5 ns; wiki_ts PGM vs binary p=0.0469). Caveat: our RMI is a textbook 2-stage linear model, not SOSD's tuned multi-stage RMI, while PGM is the upstream optimized implementation; SOSD'21's contrary finding used tuned versions of both. We therefore claim only 'upstream PGM beats our textbook RMI on 3 of 4 datasets here', not a universal law. published disagreement to acknowledge:
  PGM'20 claims PGM dominates its RMI (§7.2, p.1171); SOSD'21 finds PGM
  worse than RMI on 3/4 datasets with tuned implementations (§4.2, p.6).
  Ours (§5): where do we land, and is our RMI/PGM implementation closer to
  which paper's? Do not claim "PGM beats RMI" (or vice versa) without this caveat.
- [x] **Memory scale:** ours (index-only, 200M keys): PGM 0.19–8.51 MB (eps=64; wiki_ts smallest), RMI fixed 1.31 MB (B=16384), TLX (key,rank) map 2,112 MB overhead at 200M (10.5625 B/key; 18.5625 total — pair slots and node slack dominate). Published SOSD'21 Table 2 (32-bit amzn, N differs): PGM 14.0 MB, RMI 48.0 MB, BTree 166.0 MB. Same order of magnitude for PGM; our RMI is far smaller because B is fixed at 16384 (SOSD's tuned RMI uses far more models); TLX overhead is larger (16-byte pair slots in 280 B leaf nodes). ours bytes/key (§5) vs published index sizes
  (SOSD'21 Table 2 MB; RMI'18 Fig.4 MB; PGM'20 4 MiB matched-CSS /
  87 KiB matched-B+ on Web logs). Convert only our own bytes/key to MB/MiB
  for display, labelled as our conversion; published values stay as printed.
  Same order of magnitude per method?
- [x] **ε/bucket scaling:** PGM space falls as ε grows (books@10M tuning: eps=4 → 5,388,520 B index-only, eps=16 → 90,208 B, eps=64 → 3,512 B) while latency is U-shaped with knee eps=16–64 (window shrink vs segment-search cost) — qualitatively the published shape. RMI: latency improves to B=1024 (books) / 16384 (fb/osm/wiki) then regresses at B=262144 despite smaller max error (model-fetch cost dominates) — analogous to RMI'18's flatten/regress at 200k models. published: PGM space falls
  with ε (Table 2 % savings, §3.2) with latency rising/flattening once the
  index fits cache (§7.2); RMI'18 Fig.4 latency improves Map/LogNormal up
  to ~100k then flattens/regresses at 200k, Web improves monotonically to
  200k (§3.1). Ours: same qualitative shape per dataset?
- [x] **Build order:** ours at 200M: RMI 3.80 s (slowest) > TLX bulk-load 2.48 s > PGM 0.35–0.79 s > binary copy 0.19–0.20 s. Relative ordering RMI-slowest agrees with both SOSD'21 (RMI 80 s > PGM 38 s at 800M) and PGM'20 (RMI 30.4 s >> PGM 2.1 s). Absolute seconds differ with N/hardware; ordering-only comparison as instructed. published anchors: SOSD'21 fastest-variant
  builds at 800M amzn (RMI 80 s / PGM 38 s / RS 20 s, §4.6) vs PGM'20
  Web-logs builds (PGM 2.1 s / RMI 30.4 s, §7.2). Ours from run logs:
  same relative ordering (RMI slowest) or not? Note N differs — compare
  ordering, not absolute seconds, unless N matches.
- [x] **Final verdict:** corroborated at order-of-magnitude level — PGM beats binary search everywhere at MB-scale memory, textbook RMI is distribution-sensitive (wins books/wiki_ts, loses fb/osm_cellids), RMI build is slowest; contradicted on B-tree-vs-binary direction, traced to TLX node-layout/pointer-chasing costs of our (key,rank) map wrapper rather than to B+-trees in principle (fair map halved the gap vs the old sample-table wrapper). one sentence stating which
  published trends our numbers corroborate at order-of-magnitude level and
  which they contradict, each contradiction traced to a §4 hardware/
  protocol explanation or flagged as unexplained.

## 7. What could not be verified / was not extracted (honest negatives)

1. **SOSD'21 per-dataset (books/fb/osm/wiki) latency+memory points:** not
   published as a table. Figure 7 (p.7) plots them as curves (latency ns
   vs size MB; binary-search black line); extended plots are linked at
   https://rm.cab/lis1 (Figure 7 caption) but were not extracted for this
   file. No per-dataset point values are claimed anywhere above.
2. **PGM'20 Figure 4/5 (ε, latency, size) point values:** curve-only
   (Fig.4: 700–1000 ns × 0–10 MiB; Fig.5: 600–1800 ns). Only the
   text-stated matched-performance figures (4 MiB / 87 KiB / 341 MiB /
   874 MiB) are cited as numbers.
3. **RMI'18 experimental hardware:** not stated in the SIGMOD/arXiv v3
   paper (see §1.1). The MLSys'18 companion's "Intel-E5 CPU with 32GB RAM"
   is a different publication and is flagged as such wherever mentioned.
4. **PGM'20 Table 4 dataset:** the caption does not restate the dataset
   (the surrounding §7.4 text discusses the compressed variant generally
   after the Web-logs §7.2 experiments); rows in §2.6 therefore record the
   dataset as "not restated" rather than assuming Web logs.
5. **SOSD'21/PGM'20 cache sizes and memory-subsystem details:** not stated
   in either paper; §4 therefore argues cache effects qualitatively
   without attributing cache sizes to their machines.
6. **RMI'18 SIGMOD-pagination figures:** all RMI'18 citations use arXiv v3
   pagination (verified version); ACM-page equivalents were not verified
   and are not claimed.
