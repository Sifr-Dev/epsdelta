#!/usr/bin/env python3
"""Fill paper/main.tex placeholder macros from measured CSVs.

Reads results/summary.csv, artifacts/proofs/wilcoxon_stats.csv and
artifacts/proofs/case_studies.json (all produced by scripts/analyze.py from
results/benchmarks.csv) and rewrites the \\newcommand{\\Res...}{...} values
in paper/main.tex. Idempotent: safe to re-run after benchmarks re-run.
Knee rule (documented in the paper): PGM knee = LARGEST epsilon in
{16,64,256} (memory-minimizing: larger epsilon => fewer segments) whose
median existing-query latency at n=10^7 is within 10% of that family's
best at n=10^7; RMI knee = SMALLEST bucket count in {1024,16384,262144}
(memory-minimizing: fewer buckets => less memory) within 10% of best.
"""
import json
import re
import sys
from pathlib import Path

import pandas as pd

ROOT = Path(__file__).resolve().parent.parent
TEX = ROOT / "paper" / "main.tex"

DS = {
    "Books": ("books_200M_uint64", 200_000_000),
    "Fb": ("fb_200M_uint64", 200_000_000),
    "Osm": ("osm_cellids_200M_uint64", 200_000_000),
    "Wiki": ("wiki_ts_200M_uint64", 90_437_011),
}
MAIN = {
    "Binary": ("binary", "binary"),
    "BTree": ("tlx_btree", "tlx_btree"),
    "RMI": ("rmi", "buckets=16384;mode=binary"),
    "PGM": ("pgm", "eps=64;actual_eps=64"),
}


def replace_macro(text, name, value):
    """Replace the body of \\newcommand{\\name}{...} via a balanced scan.

    A ``[^{}]*`` regex cannot match values containing nested braces
    (e.g. \\MachineInfo contains \\texttt{-O3 -DNDEBUG}); scan brace
    depth instead, skipping backslash-escaped braces. Returns
    (text, 1) on success, (text, 0) when the macro is absent/unbalanced.
    """
    marker = "\\newcommand{\\" + name + "}"
    start = text.find(marker)
    if start < 0:
        return text, 0
    brace_open = text.find("{", start + len(marker))
    if brace_open < 0:
        return text, 0
    depth = 0
    i = brace_open
    while i < len(text):
        ch = text[i]
        if ch == "\\":
            i += 2
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[:brace_open + 1] + value + text[i:], 1
        i += 1
    return text, 0


def get(s, ds, n, idx, cfg, kind):
    r = s[(s["dataset"] == ds) & (s["n"] == n) & (s["index"] == idx)
          & (s["config"] == cfg) & (s["query_kind"] == kind)]
    if not len(r):
        raise SystemExit(f"missing summary row: {ds} n={n} {idx} {cfg} {kind}")
    return r.iloc[0]


def knee_pgm(s, ds):
    best, vals = None, {}
    for eps in (16, 64, 256):
        r = get(s, ds, 10_000_000, "pgm", f"eps={eps};actual_eps={eps}", "existing")
        vals[eps] = float(r["lookup_ns_per_query_median"])
    mn = min(vals.values())
    # Largest eps within 10% of the best latency: memory-minimizing knee.
    return max(e for e, v in vals.items() if v <= 1.10 * mn)


def knee_rmi(s, ds):
    vals = {}
    for b in (1024, 16384, 262144):
        vals[b] = min(
            float(get(s, ds, 10_000_000, "rmi", f"buckets={b};mode={m}", "existing")
                  ["lookup_ns_per_query_median"])
            for m in ("binary", "linear"))
    mn = min(vals.values())
    return min(b for b, v in vals.items() if v <= 1.10 * mn)


def main():
    s = pd.read_csv(ROOT / "results" / "summary.csv")
    w = pd.read_csv(ROOT / "artifacts" / "proofs" / "wilcoxon_stats.csv")
    c = json.loads((ROOT / "artifacts" / "proofs" / "case_studies.json").read_text())
    vals = {}
    vals["MachineInfo"] = (
        "AMD Ryzen~7 7435HS (8 cores/16 threads; 32~KiB L1d and 512~KiB L2 per core; "
        "16~MiB shared L3; up to 4.55~GHz), 15~GiB RAM, Arch Linux, "
        "g++~16.2.1 and CMake~4.5.1, C++20 with \\texttt{-O3 -DNDEBUG}")
    vals["ResCorrectnessStatus"] = (
        "100\\% pass: 35,067,327 synthetic queries and 28,000,576 real SOSD queries, "
        "0 failures")
    vals["ResNBooks"] = "200,000,000"
    vals["ResNFb"] = "200,000,000"
    vals["ResNOsm"] = "200,000,000"
    be = {(x["dataset"], x["n"], x["learned_index"]): x["break_even_queries"]
          for x in c["break_even_table"] if x["query_kind"] == "existing"}
    for tag, (ds, n) in DS.items():
        for lab, (idx, cfg) in MAIN.items():
            e = get(s, ds, n, idx, cfg, "existing")
            m = get(s, ds, n, idx, cfg, "missing")
            vals[f"Res{tag}{lab}Lat"] = f"{float(e['lookup_ns_per_query_median']):.1f}"
            vals[f"Res{tag}{lab}LatMis"] = f"{float(m['lookup_ns_per_query_median']):.1f}"
            vals[f"Res{tag}{lab}MemIdx"] = f"{float(e['size_bytes_index_only_median'])/n:.4f}"
            vals[f"Res{tag}{lab}MemTot"] = f"{float(e['bytes_per_key_median']):.4f}"
            vals[f"Res{tag}{lab}Build"] = f"{float(e['build_ms_median']):.1f}"
        for lab in ("RMI", "PGM"):
            idx, cfg = MAIN[lab]
            r = w[(w["dataset"] == ds) & (w["n"] == n)
                  & (w["query_kind"] == "existing") & (w["index_a"] == idx)
                  & (w["config_a"] == cfg) & (w["index_b"] == "binary")]
            if not len(r):
                raise SystemExit(f"missing wilcoxon row: {ds} {lab}")
            r = r.iloc[0]
            vals[f"Res{tag}{lab}Speedup"] = f"{float(r['median_speedup_ratio']):.2f}"
            vals[f"Res{tag}{lab}PValue"] = f"{float(r['p_value']):.4f}"
        vals[f"ResTunePGMKnee{tag}"] = str(knee_pgm(s, ds))
        vals[f"ResTuneRMIKnee{tag}"] = str(knee_rmi(s, ds))
        b = be.get((ds, n, "pgm"))
        vals[f"ResBreakEven{tag}"] = "never (slower per query)" if b is None else f"{b:,.0f}"
        vals[f"Res{tag}PGMMaxErr"] = "64"

    # Phase 2 tail-latency macros (Section "Tail latency (Phase 2)"):
    # existing-query percentiles from results/tail_latency_summary.csv
    # (scripts/run_tail.sh + scripts/tail_stats.py), calibration ranges from
    # results/tail_metadata.jsonl. Only the macros the prose actually uses
    # are filled; the full percentile grid lives in the generated table.
    tail_path = ROOT / "results" / "tail_latency_summary.csv"
    tail_meta_path = ROOT / "results" / "tail_metadata.jsonl"
    if tail_path.exists():
        tail = pd.read_csv(tail_path)

        def trow(ds, idx, kind="existing"):
            r = tail[(tail["dataset"] == ds) & (tail["index"] == idx)
                     & (tail["query_kind"] == kind)]
            if not len(r):
                raise SystemExit(f"missing tail row: {ds} {idx} {kind}")
            return r.iloc[0]

        DS_T = {
            "Books": "books_200M_uint64",
            "Fb": "fb_200M_uint64",
            "Osm": "osm_cellids_200M_uint64",
            "Wiki": "wiki_ts_200M_uint64",
        }
        TAIL_MACROS = {
            "Books": [("Binary", "P50"), ("PGM", "P50"), ("RMI", "P50"),
                      ("PGM", "P99"), ("Binary", "P99")],
            "Fb": [("Binary", "P50"), ("RMI", "P50"),
                   ("Binary", "P99"), ("RMI", "P99")],
            "Osm": [("Binary", "P50"), ("RMI", "P50"),
                    ("Binary", "P99"), ("RMI", "P99")],
            "Wiki": [("PGM", "P50"), ("BTree", "P50"),
                     ("BTree", "P99"), ("Binary", "P99")],
        }
        IDX_T = {"Binary": "binary", "PGM": "pgm", "RMI": "rmi",
                 "BTree": "tlx_btree"}
        # TeX control words cannot contain digits, so the macro suffixes are
        # Med (p50) and Tail (p99); the prose and tables use the p-notation.
        TAIL_SUFFIX = {"P50": "Med", "P99": "Tail"}
        for tag, entries in TAIL_MACROS.items():
            ds = DS_T[tag]
            for lab, stat in entries:
                r = trow(ds, IDX_T[lab])
                col = "p50_ns" if stat == "P50" else "p99_ns"
                vals[f"ResTail{tag}{lab}{TAIL_SUFFIX[stat]}"] = \
                    f"{float(r[col]):,.1f}"
        # Ratio/speedup macros (prose-defined derived values).
        bk_b = trow(DS_T["Books"], "binary")
        bk_p = trow(DS_T["Books"], "pgm")
        vals["ResTailBooksMedianSpeedup"] = (
            f"{float(bk_b['p50_ns']) / float(bk_p['p50_ns']):.2f}")
        vals["ResTailBooksPGMRatio"] = (
            f"{float(bk_p['p99_ns']) / float(bk_p['p50_ns']):.2f}")
        vals["ResTailBooksBinaryRatio"] = (
            f"{float(bk_b['p99_ns']) / float(bk_b['p50_ns']):.2f}")
        wk_p = trow(DS_T["Wiki"], "pgm")
        vals["ResTailWikiPGMRatio"] = (
            f"{float(wk_p['p99_ns']) / float(wk_p['p50_ns']):.2f}")
        if tail_meta_path.exists():
            metas = [json.loads(line) for line in tail_meta_path.open()
                     if line.strip()]
            ghz = [float(m["tsc_ghz"]) for m in metas if m.get("tsc_ghz")]
            ov = [float(m["null_overhead_ns"]) for m in metas
                  if m.get("null_overhead_ns") is not None]
            if ghz:
                vals["ResTailTscGhz"] = f"{min(ghz):.2f}--{max(ghz):.2f}"
            if ov:
                vals["ResTailOverheadNs"] = f"{min(ov):.1f}--{max(ov):.1f}"
    else:
        print("WARNING: results/tail_latency_summary.csv missing; "
              "tail macros keep their committed values", file=sys.stderr)

    # Phase 2 tail-reversal verification macros (controlled three-shape check:
    # serialized lfence+rdtsc, serialized plain rdtsc, pipelined batch) from
    # results/tail_reversal_verify.json (src/tail_verify.cpp). Existing-query
    # checks per dataset. Used only for ordering / overhead / ratio claims.
    verify_path = ROOT / "results" / "tail_reversal_verify.json"
    if verify_path.exists():
        vr = json.loads(verify_path.read_text())
        vchecks = vr.get("checks", {})

        def vcheck(ds):
            c = vchecks.get(f"{ds}_existing")
            if not c:
                raise SystemExit(f"missing verification check for {ds}")
            return c

        vfb = vcheck("fb_200M_uint64")
        vosm = vcheck("osm_cellids_200M_uint64")
        vals["ResVerifyFbGapLfence"] = f"{float(vfb['reversal_gap_lfence_p50_ns']):.1f}"
        vals["ResVerifyFbGapPlain"] = f"{float(vfb['reversal_gap_plain_p50_ns']):.1f}"
        vals["ResVerifyOsmGapLfence"] = f"{float(vosm['reversal_gap_lfence_p50_ns']):.1f}"
        vals["ResVerifyOsmGapPlain"] = f"{float(vosm['reversal_gap_plain_p50_ns']):.1f}"
        vals["ResVerifyFbBinRatio"] = f"{float(vfb['binary_lfence_p50_over_batch']):.2f}"
        vals["ResVerifyFbRmiRatio"] = f"{float(vfb['rmi_lfence_p50_over_batch']):.2f}"
        vals["ResVerifyOsmBinRatio"] = f"{float(vosm['binary_lfence_p50_over_batch']):.2f}"
        vals["ResVerifyOsmRmiRatio"] = f"{float(vosm['rmi_lfence_p50_over_batch']):.2f}"
        vals["ResVerifyOverheadLfence"] = \
            f"{float(vfb['null_overhead_lfence_ns']):.1f}"
    else:
        print("WARNING: results/tail_reversal_verify.json missing; "
              "verification macros keep their committed values", file=sys.stderr)

    ow = c["osm_worst_bucket"]
    wb = ow["worst_bucket"]
    vals["ResOsmRMIWorstBucketErr"] = f"{int(wb['max_abs_error']):,}"
    vals["ResOsmRMIWorstBucketId"] = str(wb["bucket"])

    text = TEX.read_text()
    missing = []
    for name, value in sorted(vals.items()):
        text, k = replace_macro(text, name, value)
        if k == 0:
            missing.append(name)
    if missing:
        print("WARNING not found in tex:", missing, file=sys.stderr)
    TEX.write_text(text)
    print(f"filled {len(vals)-len(missing)}/{len(vals)} macros; "
          f"remaining TODO placeholders: {text.count('{TODO}')}")


if __name__ == "__main__":
    main()
