#!/usr/bin/env python3
"""Analyze Epsilon Delta benchmark results.

Reads raw repetition CSVs from ``results/*.csv`` (columns produced by the
C++ harness: dataset,n,index,config,query_kind,repetition,
lookup_ns_per_query,build_ms,size_bytes_total,size_bytes_index_only,
bytes_per_key,max_abs_error), and regenerates:

* ``results/summary.csv``                     - median/IQR/min/max per group
* ``artifacts/proofs/wilcoxon_stats.csv``     - paired Wilcoxon comparisons
  with effect sizes (median speedup ratio, rank-biserial r, median paired
  difference; positive effect = index_a faster than index_b)
* ``artifacts/proofs/scaling_fits.json``      - log-log latency-vs-N fits
* ``artifacts/proofs/case_studies.json``      - break-even / smooth-win /
                                                OSM worst bucket (only from
                                                real CSVs / the raw case-study
                                                JSON when present)
* ``paper/tables/{main_results,ablation_pgm,ablation_rmi}.tex``
* ``paper/figures/{scaling,pareto,pareto_sweep,break_even_curves,
  ablation_pgm,ablation_rmi,latency_by_dataset}.pdf``

The script is deliberately tolerant: missing files, missing columns,
empty inputs and tiny (smoke) inputs all produce valid (possibly empty)
outputs instead of crashing.

Usage (defaults are repo-relative):
    uv run python scripts/analyze.py
    uv run python scripts/analyze.py --results-dir /tmp/x/results \
        --proofs-dir /tmp/x/artifacts/proofs --paper-dir /tmp/x/paper
"""

from __future__ import annotations

import argparse
import json
import math
import re
import sys
from pathlib import Path

import numpy as np
import pandas as pd

# --------------------------------------------------------------------------
# Constants
# --------------------------------------------------------------------------

EXPECTED_COLUMNS = [
    "dataset", "n", "index", "config", "query_kind", "repetition",
    "lookup_ns_per_query", "build_ms", "size_bytes_total",
    "size_bytes_index_only", "bytes_per_key", "max_abs_error",
]
GROUP_COLUMNS = ["dataset", "n", "index", "config", "query_kind"]
METRIC_COLUMNS = [
    "lookup_ns_per_query", "build_ms", "size_bytes_total",
    "size_bytes_index_only", "bytes_per_key", "max_abs_error",
]
NUMERIC_COLUMNS = ["n", "repetition"] + METRIC_COLUMNS
STRING_COLUMNS = ["dataset", "index", "config", "query_kind"]

# Lookup-column aliases accepted when the canonical name is absent.
LOOKUP_ALIASES = ["lookup_ns", "latency_ns", "ns_per_query", "lookup_ns_per_q"]

# Okabe-Ito colourblind-safe palette (yellow kept last: low contrast on white).
PALETTE = [
    "#0072B2",  # blue
    "#D55E00",  # vermillion
    "#009E73",  # bluish green
    "#E69F00",  # orange
    "#CC79A7",  # reddish purple
    "#56B4E9",  # sky blue
    "#000000",  # black
    "#F0E442",  # yellow
]


def warn(msg: str) -> None:
    print(f"WARNING: {msg}", file=sys.stderr)


# --------------------------------------------------------------------------
# Small helpers
# --------------------------------------------------------------------------

def repo_root() -> Path:
    """Repo root = parent of the scripts/ directory containing this file."""
    here = Path(__file__).resolve()
    if here.parent.name == "scripts":
        return here.parent.parent
    return Path.cwd()


def norm_name(s) -> str:
    return re.sub(r"[^a-z0-9]+", "", str(s).lower())


def is_binary_like(*names) -> bool:
    return any("binary" in norm_name(x) for x in names)


def is_btree_like(*names) -> bool:
    out = False
    for x in names:
        nn = norm_name(x)
        if "btree" in nn or nn.startswith("bplus") or "bplustree" in nn:
            out = True
    return out


def is_pgm_like(*names) -> bool:
    return any("pgm" in norm_name(x) for x in names)


def is_rmi_like(*names) -> bool:
    return any("rmi" in norm_name(x) for x in names)


def is_learned_like(*names) -> bool:
    return is_pgm_like(*names) or is_rmi_like(*names)


def latex_escape(s) -> str:
    s = "" if s is None else str(s)
    repl = {
        "\\": r"\textbackslash{}", "&": r"\&", "%": r"\%",
        "$": r"\$", "#": r"\#", "_": r"\_", "{": r"\{",
        "}": r"\}", "~": r"\textasciitilde{}", "^": r"\textasciicircum{}",
    }
    return "".join(repl.get(ch, ch) for ch in s)


def fmt_num(x, spec: str = ",.1f") -> str:
    if x is None:
        return "--"
    try:
        xf = float(x)
    except (TypeError, ValueError):
        return "--"
    if math.isnan(xf) or math.isinf(xf):
        return "--"
    return format(xf, spec)


def fmt_int(x) -> str:
    return fmt_num(x, ",.0f")


def sig_marker(p) -> str:
    """Significance stars for a p-value ('' when unavailable / n.s.)."""
    if p is None:
        return ""
    try:
        pf = float(p)
    except (TypeError, ValueError):
        return ""
    if math.isnan(pf):
        return ""
    if pf < 0.001:
        return "***"
    if pf < 0.01:
        return "**"
    if pf < 0.05:
        return "*"
    return ""


def sig_direction_marker(p, median_a, median_b) -> str:
    """Directional significance marker vs the binary baseline.

    ``$^*$`` = significantly faster than binary (two-sided p<0.05 and
    median_a lower); ``$^\\dagger$`` = significantly slower (p<0.05 and
    median_a higher); '' otherwise -- in particular never a marker when
    p>=0.05 or the medians are unavailable/equal.
    """
    try:
        pf = float(p)
        a = float(median_a)
        b = float(median_b)
    except (TypeError, ValueError):
        return ""
    if math.isnan(pf) or math.isnan(a) or math.isnan(b):
        return ""
    if pf >= 0.05 or a == b:
        return ""
    return r"$^*$" if a < b else r"$^\dagger$"


def parse_param(text, patterns):
    """First float matched by any regex in *patterns*, else None."""
    if text is None:
        return None
    s = str(text)
    for pat in patterns:
        m = re.search(pat, s, flags=re.IGNORECASE)
        if m:
            try:
                return float(m.group(1))
            except ValueError:
                continue
    return None


PGM_EPS_PATTERNS = [
    r"eps(?:ilon)?\s*[=:_-]?\s*([0-9]+(?:\.[0-9]*)?(?:[eE][+-]?[0-9]+)?)",
    r"\be\s*=\s*([0-9]+(?:\.[0-9]*)?(?:[eE][+-]?[0-9]+)?)",
]
RMI_MODEL_PATTERNS = [
    r"(?:second.?stage|stage2|buckets?|models?|n_?models?|k)\s*[=:_-]?\s*([0-9]+)",
]


def short_dataset(s) -> str:
    """Short paper label for a dataset file stem (books/fb/osm/wiki_ts)."""
    name = str(s or "")
    low = name.lower()
    if low.startswith("books"):
        return "books"
    if low.startswith("fb"):
        return "fb"
    if low.startswith("osm"):
        return "osm"
    if low.startswith("wiki"):
        return "wiki_ts"
    name = re.sub(r"_(?:\d+[MKGB]_)?uint(?:32|64)$", "", name, flags=re.IGNORECASE)
    name = re.sub(r"_200M$", "", name, flags=re.IGNORECASE)
    return name or str(s or "")


def parse_rmi_mode(text):
    """Last-mile mode ('binary'/'linear') from a config string, else None."""
    m = re.search(r"mode\s*=\s*([a-z]+)", str(text or ""), flags=re.IGNORECASE)
    return m.group(1).lower() if m else None


def _fmt_param(v) -> str:
    fv = float(v)
    return str(int(fv)) if fv == int(fv) else f"{fv:g}"


def short_config(index, config) -> str:
    """Compact table label for a config (drops redundant actual_eps/mode)."""
    cfg = str(config or "")
    if is_pgm_like(index, cfg):
        eps = parse_param(cfg, PGM_EPS_PATTERNS)
        if eps is not None:
            return f"eps={_fmt_param(eps)}"
        return re.sub(r";?actual_eps=[^;]*", "", cfg)
    if is_rmi_like(index, cfg):
        buckets = parse_param(cfg, RMI_MODEL_PATTERNS)
        mode = parse_rmi_mode(cfg)
        if buckets is not None and mode:
            return f"{_fmt_param(buckets)}/{mode}"
        if buckets is not None:
            return _fmt_param(buckets)
        return re.sub(r";?actual_eps=[^;]*", "", cfg)
    return re.sub(r";?actual_eps=[^;]*", "", cfg)


# --------------------------------------------------------------------------
# Loading
# --------------------------------------------------------------------------

def load_results(results_dir: Path) -> pd.DataFrame:
    results_dir.mkdir(parents=True, exist_ok=True)
    csv_paths = sorted(results_dir.glob("*.csv"))
    # summary.csv is our own output; never ingest it as raw input.
    csv_paths = [p for p in csv_paths if p.name != "summary.csv"]
    # tail_latency_*.csv are outputs of the separate Phase 2 tail pipeline
    # (scripts/run_tail.sh + scripts/tail_stats.py), not benchmark
    # repetitions; ingesting them would mix per-query samples into the
    # 7-repetition groups and corrupt summary/wilcoxon.
    csv_paths = [p for p in csv_paths
                 if not p.name.startswith("tail_latency")]
    if not csv_paths:
        warn(f"no CSV files in {results_dir}; producing empty outputs")
        df = pd.DataFrame(columns=EXPECTED_COLUMNS)
        return coerce_types(df)
    frames = []
    for p in csv_paths:
        try:
            frame = pd.read_csv(p)
        except Exception as exc:  # unreadable file: skip, do not crash
            warn(f"could not read {p}: {exc}")
            continue
        frame = frame.rename(columns=lambda c: str(c).strip())
        for alias in LOOKUP_ALIASES:
            if "lookup_ns_per_query" not in frame.columns and alias in frame.columns:
                frame = frame.rename(columns={alias: "lookup_ns_per_query"})
                break
        missing = [c for c in EXPECTED_COLUMNS if c not in frame.columns]
        if missing:
            warn(f"{p.name}: missing columns {missing}; filling with empty")
            for c in missing:
                frame[c] = np.nan
        frames.append(frame[EXPECTED_COLUMNS])
    if not frames:
        warn("no readable CSV inputs; producing empty outputs")
        return coerce_types(pd.DataFrame(columns=EXPECTED_COLUMNS))
    df = pd.concat(frames, ignore_index=True)
    return coerce_types(df)


def coerce_types(df: pd.DataFrame) -> pd.DataFrame:
    for c in EXPECTED_COLUMNS:
        if c not in df.columns:
            df[c] = np.nan
    for c in NUMERIC_COLUMNS:
        df[c] = pd.to_numeric(df[c], errors="coerce")
    for c in STRING_COLUMNS:
        df[c] = df[c].astype(object)
        df[c] = df[c].where(df[c].notna(), "").astype(str)
        df[c] = df[c].replace({"nan": "", "None": ""})
    return df


# --------------------------------------------------------------------------
# Aggregation
# --------------------------------------------------------------------------

def summarize(df: pd.DataFrame) -> pd.DataFrame:
    cols = GROUP_COLUMNS + ["count_rows"]
    for m in METRIC_COLUMNS:
        cols += [f"{m}_median", f"{m}_q1", f"{m}_q3", f"{m}_iqr",
                 f"{m}_min", f"{m}_max", f"{m}_count"]
    if df.empty:
        return pd.DataFrame(columns=cols)
    agg = {}
    for m in METRIC_COLUMNS:
        agg[m] = [
            ("median", "median"),
            ("q1", lambda s: s.quantile(0.25)),
            ("q3", lambda s: s.quantile(0.75)),
            ("iqr", lambda s: s.quantile(0.75) - s.quantile(0.25)),
            ("min", "min"),
            ("max", "max"),
            ("count", "count"),
        ]
    grouped = df.groupby(GROUP_COLUMNS, dropna=False, sort=True)
    try:
        summary = grouped.agg({m: ops for m, ops in agg.items()}).reset_index()
    except Exception as exc:
        warn(f"aggregation failed ({exc}); producing empty summary")
        return pd.DataFrame(columns=cols)
    # Normalise flattened aggregate names robustly regardless of pandas
    # version (multiindex columns like ('lookup_ns_per_query', 'median')).
    new_cols = []
    for c in summary.columns:
        if isinstance(c, tuple):
            new_cols.append("_".join(str(x) for x in c if x))
        else:
            new_cols.append(str(c))
    summary.columns = new_cols
    counts = grouped.size().rename("count_rows").reset_index()
    summary = summary.merge(counts, on=GROUP_COLUMNS, how="left")
    ordered = [c for c in cols if c in summary.columns]
    ordered += [c for c in summary.columns if c not in ordered]
    return summary[ordered].sort_values(GROUP_COLUMNS).reset_index(drop=True)


# --------------------------------------------------------------------------
# Paired Wilcoxon comparisons
# --------------------------------------------------------------------------

def _primary_entry(entries, predicate):
    """First (sorted) (index, config) entry satisfying predicate, else None."""
    for e in sorted(entries):
        if predicate(*e):
            return e
    return None


def wilcoxon_comparisons(df: pd.DataFrame) -> pd.DataFrame:
    out_cols = [
        "dataset", "n", "query_kind", "index_a", "config_a", "index_b",
        "config_b", "baseline_kind", "n_pairs", "W", "p_value",
        "median_speedup_ratio", "rank_biserial_r", "median_diff_ns",
        "median_a_ns", "median_b_ns",
    ]
    if df.empty or "lookup_ns_per_query" not in df.columns:
        return pd.DataFrame(columns=out_cols)
    try:
        from scipy import stats as scipy_stats
    except Exception as exc:
        warn(f"scipy unavailable ({exc}); Wilcoxon table will be empty")
        return pd.DataFrame(columns=out_cols)

    work = df[df["lookup_ns_per_query"].notna()].copy()
    if work.empty:
        return pd.DataFrame(columns=out_cols)
    # One value per (match keys, index, config): median over any duplicates.
    match_keys = ["dataset", "n", "query_kind", "repetition", "index", "config"]
    agg = (
        work.groupby(match_keys, dropna=False, sort=True)["lookup_ns_per_query"]
        .median()
        .reset_index()
    )

    rows = []
    group_keys = ["dataset", "n", "query_kind"]
    for keys, sub in agg.groupby(group_keys, dropna=False, sort=True):
        entries = sorted({(str(r["index"]), str(r["config"]))
                          for _, r in sub.iterrows()})
        if len(entries) < 2:
            continue
        baseline = _primary_entry(entries, is_binary_like)
        baseline_kind = "binary"
        if baseline is None:
            baseline = _primary_entry(entries, is_btree_like)
            baseline_kind = "btree"
        if baseline is None:
            baseline = entries[0]
            baseline_kind = "first"
        # Primary pairs: every other config vs the baseline, plus the
        # pgm-vs-rmi pair at their primary configs (added below).
        pair_set = []
        for e in entries:
            if e != baseline:
                pair_set.append((e, baseline))
        # Additionally pgm-vs-rmi at their best-median configs in this
        # group (if both families exist): representative tuned-vs-tuned.
        def _best_median_entry(predicate):
            cands = [e for e in entries if predicate(*e)]
            if not cands:
                return None
            scored = []
            for e in cands:
                vals = sub[(sub["index"] == e[0]) & (sub["config"] == e[1])][
                    "lookup_ns_per_query"]
                scored.append((float(vals.median()) if len(vals) else np.inf, e))
            return min(scored)[1]

        pgm_e = _best_median_entry(is_pgm_like)
        rmi_e = _best_median_entry(is_rmi_like)
        if pgm_e and rmi_e and pgm_e != rmi_e:
            cand = (rmi_e, pgm_e)
            if cand not in pair_set and (pgm_e, rmi_e) not in pair_set:
                pair_set.append(cand)
        seen = set()
        for (idx_a, cfg_a), (idx_b, cfg_b) in pair_set:
            if ((idx_a, cfg_a), (idx_b, cfg_b)) in seen:
                continue
            seen.add((idx_a, cfg_a, idx_b, cfg_b))
            a = sub[(sub["index"] == idx_a) & (sub["config"] == cfg_a)]
            b = sub[(sub["index"] == idx_b) & (sub["config"] == cfg_b)]
            merged = a[["repetition", "lookup_ns_per_query"]].merge(
                b[["repetition", "lookup_ns_per_query"]],
                on="repetition", suffixes=("_a", "_b"), how="inner",
            ).dropna()
            n_pairs = int(len(merged))
            rb = med_diff = np.nan
            if n_pairs == 0:
                w_stat, p_val, ratio = np.nan, np.nan, np.nan
                med_a = float(a["lookup_ns_per_query"].median()) if len(a) else np.nan
                med_b = float(b["lookup_ns_per_query"].median()) if len(b) else np.nan
            else:
                va = merged["lookup_ns_per_query_a"].to_numpy(dtype=float)
                vb = merged["lookup_ns_per_query_b"].to_numpy(dtype=float)
                med_a = float(np.median(va))
                med_b = float(np.median(vb))
                valid = vb > 0
                ratio = float(np.median(vb[valid] / va[valid])) if valid.any() and (va[valid] != 0).all() else np.nan
                diffs = vb - va
                # Effect sizes, positive = index_a (candidate) faster than
                # index_b (baseline), matching median_speedup_ratio > 1:
                #  - rank_biserial_r: (W+ - W-)/(W+ + W-) over the signed
                #    ranks of the paired differences (zeros excluded, as in
                #    the test's zero_method="wilcox");
                #  - median_diff_ns: median paired difference (baseline -
                #    candidate) in ns/query.
                nz = diffs[diffs != 0]
                if nz.size:
                    ranks = scipy_stats.rankdata(np.abs(nz))
                    w_plus = float(ranks[nz > 0].sum())
                    w_minus = float(ranks[nz < 0].sum())
                    tot = w_plus + w_minus
                    rb = (w_plus - w_minus) / tot if tot > 0 else 0.0
                else:
                    rb = 0.0
                med_diff = float(np.median(diffs)) if diffs.size else np.nan
                if np.all(diffs == 0):
                    w_stat, p_val = 0.0, 1.0
                elif n_pairs < 2:
                    w_stat, p_val = np.nan, np.nan
                else:
                    try:
                        res = scipy_stats.wilcoxon(
                            vb, va, alternative="two-sided", zero_method="wilcox")
                        w_stat, p_val = float(res.statistic), float(res.pvalue)
                    except Exception:
                        w_stat, p_val = np.nan, np.nan
            dataset, n_val, qk = keys
            rows.append({
                "dataset": dataset, "n": n_val, "query_kind": qk,
                "index_a": idx_a, "config_a": cfg_a,
                "index_b": idx_b, "config_b": cfg_b,
                "baseline_kind": baseline_kind,
                "n_pairs": n_pairs,
                "W": w_stat, "p_value": p_val,
                "median_speedup_ratio": ratio,
                "rank_biserial_r": rb,
                "median_diff_ns": med_diff,
                "median_a_ns": float(med_a) if med_a == med_a else np.nan,
                "median_b_ns": float(med_b) if med_b == med_b else np.nan,
            })
    if not rows:
        return pd.DataFrame(columns=out_cols)
    out = pd.DataFrame(rows, columns=out_cols)
    return out.sort_values(
        ["dataset", "n", "query_kind", "index_a", "config_a"]).reset_index(drop=True)


# --------------------------------------------------------------------------
# Scaling fits
# --------------------------------------------------------------------------

def scaling_fits(summary: pd.DataFrame) -> dict:
    fits = []
    if summary.empty or "lookup_ns_per_query_median" not in summary.columns:
        return {"fits": fits, "notes": "no summary data"}
    lat_col = "lookup_ns_per_query_median"
    # Best (minimum-median-latency) config per (dataset,n,index,query_kind),
    # so the fit tracks the tuned index, not an arbitrary config.
    s = summary.copy()
    s = s[(s["n"] > 0) & (s[lat_col] > 0)]
    if s.empty:
        return {"fits": fits, "notes": "no positive n/latency points"}
    best = (
        s.sort_values(lat_col)
        .drop_duplicates(subset=["dataset", "n", "index", "query_kind"], keep="first")
        .sort_values(["dataset", "index", "query_kind", "n"])
    )
    for (dataset, index, qk), sub in best.groupby(
            ["dataset", "index", "query_kind"], dropna=False, sort=True):
        sub = sub.dropna(subset=["n", lat_col])
        entry = {
            "dataset": str(dataset), "index": str(index),
            "query_kind": str(qk), "n_points": int(len(sub)),
            "slope_loglog": None, "intercept_log10": None,
            "r_squared": None,
        }
        if len(sub) >= 2 and sub["n"].nunique() >= 2:
            x = np.log10(sub["n"].to_numpy(dtype=float))
            y = np.log10(sub[lat_col].to_numpy(dtype=float))
            try:
                slope, intercept = np.polyfit(x, y, 1)
                pred = slope * x + intercept
                ss_res = float(np.sum((y - pred) ** 2))
                ss_tot = float(np.sum((y - y.mean()) ** 2))
                r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else None
                entry.update({
                    "slope_loglog": float(slope),
                    "intercept_log10": float(intercept),
                    "r_squared": float(r2) if r2 is not None else None,
                })
            except Exception as exc:
                entry["fit_error"] = str(exc)
        else:
            entry["note"] = "fewer than 2 distinct n values"
        fits.append(entry)
    return {
        "fits": fits,
        "definition": (
            "log10(median lookup_ns_per_query) vs log10(n), ordinary "
            "least squares; per (dataset,n,index,query_kind) the "
            "minimum-median config is used."
        ),
    }


# --------------------------------------------------------------------------
# Case studies / break-even
# --------------------------------------------------------------------------

def _first_present(record: dict, aliases):
    """Case-insensitive first value among alias keys (top level + 1 nest)."""
    if not isinstance(record, dict):
        return None
    lowered = {}
    for k, v in record.items():
        lowered[str(k).lower()] = v
        if isinstance(v, dict):
            for k2, v2 in v.items():
                lowered.setdefault(str(k2).lower(), v2)
    for a in aliases:
        if a in lowered and lowered[a] is not None:
            return lowered[a]
    return None


def _as_float(x):
    try:
        xf = float(x)
        return xf if math.isfinite(xf) else None
    except (TypeError, ValueError):
        return None


def break_even(build_learned_ms, build_binary_ms,
               lat_learned_ns, lat_binary_ns):
    """Queries until the learned index's extra build cost is repaid."""
    bl, bb = _as_float(build_learned_ms), _as_float(build_binary_ms)
    ll, lb = _as_float(lat_learned_ns), _as_float(lat_binary_ns)
    if None in (bl, bb, ll, lb):
        return None
    saving_ns = lb - ll
    if saving_ns <= 0:
        return None  # never repaid: slower per query
    extra_ns = (bl - bb) * 1e6
    if extra_ns <= 0:
        return 0.0  # already ahead before the first query
    return extra_ns / saving_ns


def normalize_raw_records(data):
    if isinstance(data, list):
        return [r for r in data if isinstance(r, dict)], data
    if isinstance(data, dict):
        for key in ("records", "case_studies", "data", "results"):
            if isinstance(data.get(key), list):
                return [r for r in data[key] if isinstance(r, dict)], data
        # Dict keyed by dataset/name -> flatten, remembering the key.
        recs = []
        for k, v in data.items():
            if isinstance(v, dict):
                r = dict(v)
                r.setdefault("dataset", k)
                recs.append(r)
            elif isinstance(v, list):
                for item in v:
                    if isinstance(item, dict):
                        r = dict(item)
                        r.setdefault("dataset", k)
                        recs.append(r)
        return recs, data
    return [], data


def find_osm_worst_bucket(records):
    """Search raw records for an OSM bucket/segment list; report its worst."""
    candidates = []
    for rec in records:
        ds = str(_first_present(rec, ["dataset", "name"]) or "")
        # Explicit scalar fields first.
        wb = _first_present(rec, ["worst_bucket", "max_error_bucket",
                                  "worst_segment", "osm_worst_bucket"])
        if wb is not None:
            candidates.append({"dataset": ds, "worst_bucket": wb,
                               "source": "raw explicit field"})
        # Recursive search for bucket/segment lists with numeric errors.
        def walk(obj, path=""):
            if isinstance(obj, dict):
                for k, v in obj.items():
                    walk(v, f"{path}.{k}" if path else str(k))
            elif isinstance(obj, list):
                dicts = [x for x in obj if isinstance(x, dict)]
                if dicts and any("bucket" in path.lower()
                                 or "segment" in path.lower()
                                 or "bin" in path.lower()
                                 for _ in [0]):
                    for d in dicts:
                        err = _as_float(_first_present(
                            d, ["max_abs_error", "error", "max_error",
                                "abs_error", "latency_ns", "lookup_ns"]))
                        if err is not None:
                            candidates.append({
                                "dataset": ds, "bucket": d,
                                "error_value": err, "path": path,
                                "source": "raw bucket/segment list",
                            })
                for i, item in enumerate(obj):
                    walk(item, f"{path}[{i}]")
        walk(rec)
    if not candidates:
        return None
    osm = [c for c in candidates if "osm" in c["dataset"].lower()]
    pool = osm if osm else candidates
    with_err = [c for c in pool if c.get("error_value") is not None]
    if with_err:
        worst = max(with_err, key=lambda c: c["error_value"])
        return {
            "dataset": worst["dataset"],
            "worst_bucket": worst["bucket"],
            "error_value": worst["error_value"],
            "source": worst["source"],
            "path": worst.get("path"),
            "scope": "osm" if osm else "all datasets (no osm bucket list found)",
        }
    return {"dataset": pool[0]["dataset"], "worst_bucket": pool[0].get("worst_bucket"),
            "source": pool[0]["source"], "scope": "osm" if osm else "all datasets"}


def case_studies(summary, wilcoxon, raw_path: Path) -> dict:
    has_raw = raw_path.exists()
    records, raw_obj = [], None
    if has_raw:
        try:
            raw_obj = json.loads(raw_path.read_text(encoding="utf-8"))
            records, _ = normalize_raw_records(raw_obj)
        except Exception as exc:
            warn(f"could not parse {raw_path}: {exc}")
            records, raw_obj = [], None

    # --- break-even from raw records (explicit fields only) ---
    be_raw = []
    smooth_flags = []
    for rec in records:
        ds = _first_present(rec, ["dataset", "name"])
        learned = _first_present(rec, ["index", "learned_index", "candidate", "config"])
        smooth = _first_present(rec, ["smooth", "is_smooth", "cdf_smooth",
                                      "smooth_cdf", "smooth_win", "win"])
        if smooth is not None:
            smooth_flags.append({"dataset": ds, "value": smooth})
        be = break_even(
            _first_present(rec, ["build_ms_learned", "build_learned_ms",
                                 "build_ms_candidate", "build_ms_index"]),
            _first_present(rec, ["build_ms_binary", "build_binary_ms",
                                 "build_ms_baseline"]),
            _first_present(rec, ["lookup_ns_learned", "lookup_learned_ns",
                                 "lookup_ns_candidate", "lookup_ns_index",
                                 "per_query_learned_ns"]),
            _first_present(rec, ["lookup_ns_binary", "lookup_binary_ns",
                                 "lookup_ns_baseline", "per_query_baseline_ns"]),
        )
        # Fallback: generic field names when the record is clearly a pair.
        if be is None:
            be = break_even(
                _first_present(rec, ["build_ms"]),
                _first_present(rec, ["build_ms_binary", "build_ms_baseline"]),
                _first_present(rec, ["lookup_ns_per_query", "lookup_ns"]),
                _first_present(rec, ["lookup_ns_binary", "lookup_ns_baseline"]),
            )
        if be is not None:
            be_raw.append({
                "dataset": ds, "learned": learned,
                "break_even_queries": be, "source": "case_studies_raw.json",
            })

    # --- break-even + smooth-win derived from the real summary CSVs ---
    be_table, smooth_wins = [], []
    if not summary.empty and "lookup_ns_per_query_median" in summary.columns:
        # Exact binary-baseline rows only (index_b is binary): auxiliary
        # pairs such as rmi-vs-pgm share the same index_a key but must not
        # supply the vs-binary p-value.
        p_lookup = {(r["dataset"], r["n"], r["query_kind"], r["index_a"],
                     r["config_a"]): r["p_value"]
                    for _, r in wilcoxon.iterrows()
                    if is_binary_like(r.get("index_b"))} if not wilcoxon.empty else {}
        build_col = ("build_ms_median" if "build_ms_median" in summary.columns
                     else None)
        for (dataset, n_val, qk), sub in summary.groupby(
                ["dataset", "n", "query_kind"], dropna=False, sort=True):
            entries = sorted({(str(r["index"]), str(r["config"]))
                              for _, r in sub.iterrows()})
            baseline = _primary_entry(entries, is_binary_like)
            if baseline is None:
                continue
            brow = sub[(sub["index"] == baseline[0])
                       & (sub["config"] == baseline[1])]
            if brow.empty:
                continue
            brow = brow.iloc[0]
            for _, row in sub.iterrows():
                if (str(row["index"]), str(row["config"])) == baseline:
                    continue
                if not is_learned_like(row["index"], row["config"]):
                    continue
                be = break_even(
                    row.get(build_col) if build_col else None,
                    brow.get(build_col) if build_col else None,
                    row.get("lookup_ns_per_query_median"),
                    brow.get("lookup_ns_per_query_median"),
                )
                entry = {
                    "dataset": str(dataset), "n": row.get("n"),
                    "query_kind": str(qk),
                    "learned_index": str(row["index"]),
                    "learned_config": str(row["config"]),
                    "baseline_index": str(baseline[0]),
                    "baseline_config": str(baseline[1]),
                    "median_lookup_ns_learned": _jsonable(row.get("lookup_ns_per_query_median")),
                    "median_lookup_ns_baseline": _jsonable(brow.get("lookup_ns_per_query_median")),
                    "build_ms_learned_median": _jsonable(row.get(build_col)) if build_col else None,
                    "build_ms_baseline_median": _jsonable(brow.get(build_col)) if build_col else None,
                    "break_even_queries": be,
                }
                be_table.append(entry)
                p_key = (dataset, n_val, qk, str(row["index"]), str(row["config"]))
                p_val = p_lookup.get(p_key)
                if (pd.notna(row.get("lookup_ns_per_query_median"))
                        and pd.notna(brow.get("lookup_ns_per_query_median"))
                        and float(row["lookup_ns_per_query_median"])
                        < float(brow["lookup_ns_per_query_median"])):
                    smooth_wins.append({
                        "dataset": str(dataset), "n": row.get("n"),
                        "query_kind": str(qk),
                        "winner_index": str(row["index"]),
                        "winner_config": str(row["config"]),
                        "baseline_index": str(baseline[0]),
                        "p_value_vs_binary": _jsonable(p_val),
                        "derivation": "learned median < binary median in results/summary.csv",
                    })

    osm_worst = find_osm_worst_bucket(records) if records else None
    if osm_worst is None and not summary.empty:
        # Derived fallback (labelled as such): worst OSM config by max_abs_error.
        if "max_abs_error_max" in summary.columns:
            osm = summary[summary["dataset"].astype(str).str.contains(
                "osm", case=False, na=False)]
            osm = osm[osm["max_abs_error_max"].notna()]
            if not osm.empty:
                worst = osm.sort_values("max_abs_error_max").iloc[-1]
                osm_worst = {
                    "dataset": str(worst["dataset"]),
                    "worst_bucket": None,
                    "error_value": _jsonable(worst["max_abs_error_max"]),
                    "worst_config_by_max_abs_error": {
                        "index": str(worst["index"]), "config": str(worst["config"]),
                        "n": _jsonable(worst.get("n")),
                    },
                    "source": "results/summary.csv (no bucket list in raw case studies)",
                    "scope": "osm",
                }

    return {
        "raw_case_studies_present": bool(has_raw),
        "raw_case_studies_path": str(raw_path) if has_raw else None,
        "n_raw_records": len(records),
        "smooth_win_datasets": smooth_wins,
        "raw_smooth_win_flags": smooth_flags,
        "osm_worst_bucket": osm_worst,
        "break_even_table": be_table,
        "break_even_from_raw": be_raw,
        "notes": (
            "break_even_queries = (build_learned_ms - build_binary_ms)*1e6 "
            "/ (median_lookup_binary_ns - median_lookup_learned_ns); "
            "null when the learned index is not faster per query. "
            "smooth_win_datasets are derived from summary.csv medians "
            "(learned < binary); raw flags are preserved separately."
        ),
        # Condensed raw records (full per-bucket lists stay in results/case_*.json):
        "raw_records": (
            [
                {
                    "dataset": r.get("dataset"), "n": r.get("n"),
                    "buckets": r.get("buckets"), "mode": r.get("mode"),
                    "max_abs_error": r.get("max_abs_error"),
                    "worst_bucket": (
                        max(r["bucket_errors"], key=lambda b: b.get("max_abs_error", 0))
                        if isinstance(r.get("bucket_errors"), list) and r["bucket_errors"]
                        else None
                    ),
                    "n_buckets_dumped": (
                        len(r["bucket_errors"])
                        if isinstance(r.get("bucket_errors"), list) else None
                    ),
                }
                for r in records
            ]
            if records else ([] if has_raw else None)
        ),
    }


def _jsonable(x):
    if x is None:
        return None
    if isinstance(x, (np.floating, float)):
        return float(x) if math.isfinite(float(x)) else None
    if isinstance(x, (np.integer, int)):
        return int(x)
    if isinstance(x, (np.bool_, bool)):
        return bool(x)
    try:
        if pd.isna(x):
            return None
    except (TypeError, ValueError):
        pass
    return x


# --------------------------------------------------------------------------
# LaTeX tables
# --------------------------------------------------------------------------

def _sig_lookup(wilcoxon: pd.DataFrame) -> dict:
    """(dataset,n,query_kind,index_a,config_a) -> (p, median_a, median_b).

    Exact-key (dataset, n, query_kind, index, config) paired-Wilcoxon
    comparisons against the binary-search baseline ONLY: rows whose
    ``index_b`` is binary-like. The auxiliary pgm-vs-rmi pair is excluded
    even though its group ``baseline_kind`` is also "binary" -- keying on
    baseline_kind (and keeping the smallest p per index_a key) let the
    rmi-vs-pgm p-value masquerade as the rmi-vs-binary p-value (e.g. wiki
    missing-query RMI: p=0.297 vs binary was starred via p=0.016 vs pgm).
    Never pooled across query kinds, configs, or baselines.
    """
    out = {}
    if wilcoxon.empty:
        return out
    for r in wilcoxon.to_dict("records"):
        if not is_binary_like(r.get("index_b")):
            continue
        key = (r["dataset"], r["n"], r["query_kind"], r["index_a"], r["config_a"])
        cand = (r.get("p_value"), r.get("median_a_ns"), r.get("median_b_ns"))
        prev = out.get(key)
        if prev is None:
            out[key] = cand
            continue
        # Duplicate exact binary rows (not expected after aggregation):
        # keep the smallest p deterministically; still binary-only.
        try:
            if pd.notna(cand[0]) and (pd.isna(prev[0])
                                      or float(cand[0]) < float(prev[0])):
                out[key] = cand
        except (TypeError, ValueError):
            pass
    return out


TABLE_HEADER = (
    "% Generated by scripts/analyze.py -- do not edit by hand.\n"
    "% Significance (main table, paired Wilcoxon vs the binary-search "
    "baseline from artifacts/proofs/wilcoxon_stats.csv, exact "
    "(dataset,N,query,index,config) rows only): $^*$ = significantly "
    "faster than binary (two-sided p<0.05 and median lower); "
    "$^\\dagger$ = significantly slower than binary (two-sided p<0.05 "
    "and median higher); no marker = p>=0.05 or no binary comparison. "
    "Bold = best (minimum) median latency in its group.\n"
)


def write_main_table(summary, wilcoxon, path: Path) -> None:
    sig = _sig_lookup(wilcoxon)
    # Paper scope: held-out main configurations at full (deduped) N only.
    # (All other groups remain in summary.csv; this keeps the printed table
    # to one page. Wiki's full N is its deduped 90,437,011.)
    if not summary.empty:
        max_n = summary.groupby("dataset")["n"].transform("max")
        main_cfg = (
            summary["config"].isin(["binary", "tlx_btree",
                                    "eps=64;actual_eps=64",
                                    "buckets=16384;mode=binary"]))
        summary = summary[main_cfg & (summary["n"] == max_n)]
    lines = [TABLE_HEADER]
    header = (r"Dataset & $N$ & Query & Index & Config & "
              r"Median (ns/query) & IQR & Sig. \\")
    lines.append(r"\begin{tabular}{lllclrrr}")
    lines.append(r"\hline")
    lines.append(header)
    lines.append(r"\hline")
    if summary.empty:
        lines.append(r"\multicolumn{8}{l}{No data available.} \\")
    else:
        best_keys = set()
        lat = "lookup_ns_per_query_median"
        for keys, sub in summary.groupby(
                ["dataset", "n", "query_kind"], dropna=False):
            if lat in sub.columns and sub[lat].notna().any():
                mn = sub[lat].min()
                for idx, row in sub.iterrows():
                    if pd.notna(row.get(lat)) and row.get(lat) == mn:
                        best_keys.add(idx)
        for idx, row in summary.iterrows():
            med = row.get(lat)
            med_s = fmt_num(med)
            if idx in best_keys:
                med_s = r"\textbf{" + med_s + "}"
            key = (row["dataset"], row["n"], row["query_kind"],
                   row["index"], row["config"])
            entry = sig.get(key)
            marker = sig_direction_marker(*entry) if entry else ""
            iqr = fmt_num(row.get("lookup_ns_per_query_iqr"))
            lines.append(
                f"{latex_escape(short_dataset(row.get('dataset')))} & "
                f"{fmt_int(row.get('n'))} & "
                f"{latex_escape(row.get('query_kind'))} & "
                f"{latex_escape(row.get('index'))} & "
                f"{latex_escape(short_config(row.get('index'), row.get('config')))} & "
                f"{med_s} & {iqr} & {marker} \\\\"
            )
    lines.append(r"\hline")
    lines.append(r"\end{tabular}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def write_ablation_table(summary, path: Path, kind: str) -> None:
    kind = kind.lower()
    lines = [TABLE_HEADER]
    if kind == "pgm":
        title_note = "% Rows: configs whose index/config mentions PGM.\n"
        pred = is_pgm_like
    else:
        title_note = "% Rows: configs whose index/config mentions RMI.\n"
        pred = is_rmi_like
    lines.append(title_note)
    lines.append(r"\begin{tabular}{lllrrrrrrr}")
    lines.append(r"\hline")
    lines.append(
        r"Dataset & $N$ & Query & Config & Med ns/q & IQR & "
        r"Build ms & Idx B & B/key & MaxErr \\")
    lines.append(r"\hline")
    sub_all = summary
    if not summary.empty:
        mask = summary.apply(
            lambda r: pred(r.get("index"), r.get("config")), axis=1)
        # Paper scope: tuning ablations at n=10^7, existing queries (as the
        # table captions state); all groups remain in summary.csv.
        sub_all = summary[mask & (summary["n"] == 10_000_000)
                          & (summary["query_kind"] == "existing")]
    if not sub_all.empty:
        # Numeric (not lexicographic) order by the swept parameter parsed
        # from the config: eps for PGM, buckets then mode for RMI.
        sub_all = sub_all.copy()
        if kind == "pgm":
            sub_all["_param"] = [parse_param(r.get("config"), PGM_EPS_PATTERNS)
                                 for _, r in sub_all.iterrows()]
            sub_all["_mode"] = ""
        else:
            sub_all["_param"] = [parse_param(r.get("config"), RMI_MODEL_PATTERNS)
                                 for _, r in sub_all.iterrows()]
            sub_all["_mode"] = [parse_rmi_mode(r.get("config")) or ""
                                for _, r in sub_all.iterrows()]
        sub_all = sub_all.sort_values(
            ["dataset", "_param", "_mode", "config"], kind="mergesort")
    if sub_all.empty:
        lines.append(r"\multicolumn{10}{l}{No data available.} \\")
    else:
        lat = "lookup_ns_per_query_median"
        best_keys = set()
        for _, sub in sub_all.groupby(["dataset", "n", "query_kind"], dropna=False):
            if lat in sub.columns and sub[lat].notna().any():
                mn = sub[lat].min()
                for idx, row in sub.iterrows():
                    if pd.notna(row.get(lat)) and row.get(lat) == mn:
                        best_keys.add(idx)
        for idx, row in sub_all.iterrows():
            med_s = fmt_num(row.get(lat))
            if idx in best_keys:
                med_s = r"\textbf{" + med_s + "}"
            lines.append(
                f"{latex_escape(short_dataset(row.get('dataset')))} & "
                f"{fmt_int(row.get('n'))} & "
                f"{latex_escape(row.get('query_kind'))} & "
                f"{latex_escape(short_config(row.get('index'), row.get('config')))} & "
                f"{med_s} & {fmt_num(row.get('lookup_ns_per_query_iqr'))} & "
                f"{fmt_num(row.get('build_ms_median'))} & "
                f"{fmt_int(row.get('size_bytes_index_only_median'))} & "
                f"{fmt_num(row.get('bytes_per_key_median'), ',.2f')} & "
                f"{fmt_num(row.get('max_abs_error_max'), ',.0f')} \\\\"
            )
    lines.append(r"\hline")
    lines.append(r"\end{tabular}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


# --------------------------------------------------------------------------
# Plots
# --------------------------------------------------------------------------

def setup_plot_style() -> None:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    plt.rcParams.update({
        "font.size": 9,
        "axes.titlesize": 10,
        "axes.labelsize": 9,
        "xtick.labelsize": 8,
        "ytick.labelsize": 8,
        "legend.fontsize": 8,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.grid": True,
        "grid.alpha": 0.3,
        "grid.linewidth": 0.5,
        "lines.linewidth": 1.6,
        "lines.markersize": 5,
        "figure.dpi": 150,
        "savefig.bbox": "tight",
        "pdf.fonttype": 42,
        "ps.fonttype": 42,
    })


def _save(fig, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(path, format="pdf")
    import matplotlib.pyplot as plt
    plt.close(fig)


def _placeholder(path: Path, title: str) -> None:
    import matplotlib.pyplot as plt
    fig, ax = plt.subplots(figsize=(6, 4))
    ax.set_title(title)
    ax.text(0.5, 0.5, "No data available", ha="center", va="center",
            transform=ax.transAxes)
    ax.set_xticks([]); ax.set_yticks([])
    _save(fig, path)


def _index_colors(names):
    return {n: PALETTE[i % len(PALETTE)] for i, n in enumerate(sorted(names))}


def plot_scaling(summary, path: Path) -> None:
    import matplotlib.pyplot as plt
    lat = "lookup_ns_per_query_median"
    if summary.empty or lat not in summary.columns:
        return _placeholder(path, "Latency vs. $N$ (log--log)")
    s = summary[(summary["n"] > 0) & (summary[lat] > 0)].copy()
    if s.empty:
        return _placeholder(path, "Latency vs. $N$ (log--log)")
    best = (s.sort_values(lat)
            .drop_duplicates(subset=["dataset", "n", "index", "query_kind"], keep="first"))
    datasets = sorted(best["dataset"].astype(str).unique())
    colors = _index_colors(best["index"].unique())
    # One panel per dataset (grid), one line per index.
    ncols = int(math.ceil(math.sqrt(len(datasets)))) or 1
    nrows = int(math.ceil(len(datasets) / ncols)) or 1
    fig, axes = plt.subplots(nrows, ncols, figsize=(3.2 * ncols, 2.8 * nrows),
                             squeeze=False, sharex=True, sharey=True)
    axes_flat = axes.ravel()
    for ax, ds in zip(axes_flat, datasets):
        sub = best[best["dataset"] == ds]
        # Primary query kind only, to avoid mixing workloads on one line.
        qks = sorted(sub["query_kind"].astype(str).unique())
        if qks:
            sub = sub[sub["query_kind"] == qks[0]]
        for idx_name, isub in sub.groupby("index"):
            isub = isub.sort_values("n")
            ax.plot(isub["n"], isub[lat], marker="o", color=colors.get(idx_name, PALETTE[0]),
                    label=str(idx_name))
        # O(log N) reference, normalised through the first plotted point.
        try:
            pts = sub.sort_values("n")
            if pts["n"].nunique() >= 2:
                n0, y0 = float(pts["n"].iloc[0]), float(pts[lat].min())
                xs = np.array([pts["n"].min(), pts["n"].max()], dtype=float)
                ref = y0 * np.log2(xs) / math.log2(n0) if n0 > 1 else xs * 0 + y0
                ax.plot(xs, ref, linestyle="--", color="#333333", linewidth=1.0,
                        label=r"$O(\log N)$ (normalised)")
        except Exception:
            pass
        ax.set_xscale("log"); ax.set_yscale("log")
        ax.set_title(str(ds))
        ax.set_xlabel("$N$ (keys)")
    for ax in axes_flat[len(datasets):]:
        ax.set_visible(False)
    axes_flat[0].set_ylabel("Median lookup (ns/query)")
    handles, labels = axes_flat[0].get_legend_handles_labels()
    fig.subplots_adjust(top=0.82, bottom=0.34, hspace=0.55, wspace=0.25)
    if handles:
        fig.legend(handles, labels, loc="lower center", ncol=min(4, len(handles)),
                   frameon=False, bbox_to_anchor=(0.5, 0.0))
    fig.suptitle("Latency scaling (log--log, best config per index)", y=0.98)
    _save(fig, path)


def _largest_n_primary(summary):
    """Rows restricted to each dataset's largest N and primary query kind."""
    if summary.empty:
        return summary
    out = []
    for ds, sub in summary.groupby("dataset", dropna=False):
        sub2 = sub[sub["n"] == sub["n"].max()] if sub["n"].notna().any() else sub
        qks = sorted(sub2["query_kind"].astype(str).unique())
        if qks:
            sub2 = sub2[sub2["query_kind"] == qks[0]]
        out.append(sub2)
    return pd.concat(out, ignore_index=True) if out else summary


def plot_pareto(summary, path: Path) -> None:
    import matplotlib.pyplot as plt
    lat = "lookup_ns_per_query_median"
    if summary.empty or lat not in summary.columns:
        return _placeholder(path, "Memory vs. latency (Pareto)")
    s = _largest_n_primary(summary).copy()
    # Memory: INDEX-ONLY bytes/key (index bytes / n), NOT total bytes/key
    # (which is ~8-9.7 for every index because it includes the raw keys).
    if "size_bytes_index_only_median" in s.columns and "n" in s.columns:
        s["mem"] = s["size_bytes_index_only_median"] / s["n"]
        xlabel = "Index-only memory (bytes/key)"
    elif "bytes_per_key_median" in s.columns:
        s["mem"] = s["bytes_per_key_median"]
        xlabel = "Total memory (bytes/key; index-only unavailable)"
    else:
        return _placeholder(path, "Memory vs. latency (Pareto)")
    s = s[(s["mem"] > 0) & (s[lat] > 0)]
    if s.empty:
        return _placeholder(path, "Memory vs. latency (Pareto)")
    colors = _index_colors(s["index"].unique())
    datasets = sorted(s["dataset"].astype(str).unique())
    markers = ["o", "s", "^", "D", "P", "X"]
    fig, ax = plt.subplots(figsize=(6.5, 4.2))
    for di, ds in enumerate(datasets):
        sub = s[s["dataset"] == ds]
        for idx_name, isub in sub.groupby("index"):
            ax.scatter(isub["mem"], isub[lat],
                       color=colors.get(idx_name, PALETTE[0]),
                       marker=markers[di % len(markers)], s=55, alpha=0.85,
                       edgecolors="white", linewidths=0.5,
                       label=f"{idx_name} ({ds})" if len(datasets) > 1 else str(idx_name))
    ax.set_xscale("log"); ax.set_yscale("log")
    ax.set_xlabel(xlabel)
    ax.set_ylabel("Median lookup (ns/query)")
    ax.set_title("Memory--latency Pareto (largest $N$ per dataset)")
    ax.legend(frameon=False, ncol=2)
    _save(fig, path)


def _tuning_knees(s: pd.DataFrame, ds: str):
    """PGM/RMI knees on the tuning split, fill_macros.py rule.

    PGM: largest eps in {16,64,256} within 10% of the family's best median
    at n=10M (memory-minimizing: larger eps => fewer segments). RMI:
    smallest bucket in {1024,16384,262144} within 10% of best (min across
    last-mile modes). Returns (pgm_eps_or_None, (rmi_bucket, rmi_mode)_or_None).
    """
    lat = "lookup_ns_per_query_median"

    def _row(index, config):
        r = s[(s["dataset"] == ds) & (s["n"] == 10_000_000)
              & (s["index"] == index) & (s["config"] == config)
              & (s["query_kind"] == "existing")]
        return float(r[lat].iloc[0]) if len(r) else None

    pgm_vals = {e: _row("pgm", f"eps={e};actual_eps={e}") for e in (16, 64, 256)}
    pgm_vals = {e: v for e, v in pgm_vals.items() if v is not None}
    pgm_knee = None
    if pgm_vals:
        mn = min(pgm_vals.values())
        within = [e for e, v in pgm_vals.items() if v <= 1.10 * mn]
        if within:
            pgm_knee = max(within)

    rmi_vals = {}
    for b in (1024, 16384, 262144):
        modes = [(m, _row("rmi", f"buckets={b};mode={m}")) for m in ("binary", "linear")]
        modes = [(m, v) for m, v in modes if v is not None]
        if modes:
            rmi_vals[b] = min(modes, key=lambda mv: mv[1])
    rmi_knee = None
    if rmi_vals:
        mn = min(v[1] for v in rmi_vals.values())
        within = [b for b, v in rmi_vals.items() if v[1] <= 1.10 * mn]
        if within:
            rmi_knee = min(within)
            rmi_knee = (rmi_knee, rmi_vals[rmi_knee][0])
    return pgm_knee, rmi_knee


def plot_pareto_sweep(summary: pd.DataFrame, path: Path) -> None:
    """Tuning-split memory-vs-latency sweep (seed 777, 10M prefixes).

    Points: PGM eps in {4,16,64,256,1024} and RMI buckets {1024,16384,
    262144} x {binary,linear} last mile, all at n=10M on the tuning seed,
    existing queries. Stars mark the knees (10% rule, _tuning_knees).
    Binary/TLX are deliberately absent: their 10M ladder rows use the
    held-out seed, and mixing seeds inside one panel would violate the
    tuning/held-out split.
    """
    import matplotlib.pyplot as plt
    lat = "lookup_ns_per_query_median"
    if (summary.empty or lat not in summary.columns
            or "size_bytes_index_only_median" not in summary.columns):
        return _placeholder(path, "Pareto sweep (tuning)")
    s = summary[(summary["n"] == 10_000_000)
                & (summary["query_kind"] == "existing")
                & (summary["index"].isin(["pgm", "rmi"]))].copy()
    s["mem"] = s["size_bytes_index_only_median"] / s["n"]
    s = s[(s["mem"] > 0) & (s[lat] > 0)]
    if s.empty:
        return _placeholder(path, "Pareto sweep (tuning)")
    datasets = sorted(s["dataset"].astype(str).unique(), key=short_dataset)
    fig, axes = plt.subplots(2, 2, figsize=(6.9, 5.4), squeeze=False)
    for di, ds in enumerate(datasets[:4]):
        ax = axes.flat[di]
        sub = s[s["dataset"] == ds]
        for index, color, marker in (("pgm", "#009E73", "o"),
                                     ("rmi", "#D55E00", "s")):
            pts = sub[sub["index"] == index]
            if pts.empty:
                continue
            ax.scatter(pts["mem"], pts[lat], color=color, marker=marker,
                       s=42, alpha=0.9, edgecolors="white", linewidths=0.5,
                       label=f"{index} (all configs)")
        pgm_knee, rmi_knee = _tuning_knees(s, ds)
        if pgm_knee is not None:
            r = sub[(sub["index"] == "pgm")
                    & (sub["config"] == f"eps={pgm_knee};actual_eps={pgm_knee}")]
            if len(r):
                ax.scatter([float(r["mem"].iloc[0])], [float(r[lat].iloc[0])],
                           facecolors="none", edgecolors="black", s=170,
                           linewidths=1.4, marker="*")
                ax.annotate(f"knee eps={pgm_knee}",
                            (float(r["mem"].iloc[0]), float(r[lat].iloc[0])),
                            textcoords="offset points", xytext=(6, -10),
                            fontsize=7)
        if rmi_knee is not None:
            b, mode = rmi_knee
            r = sub[(sub["index"] == "rmi")
                    & (sub["config"] == f"buckets={b};mode={mode}")]
            if len(r):
                ax.scatter([float(r["mem"].iloc[0])], [float(r[lat].iloc[0])],
                           facecolors="none", edgecolors="black", s=170,
                           linewidths=1.4, marker="*")
                ax.annotate(f"knee B={b}/{mode}",
                            (float(r["mem"].iloc[0]), float(r[lat].iloc[0])),
                            textcoords="offset points", xytext=(6, 6),
                            fontsize=7)
        ax.set_xscale("log")
        ax.set_yscale("log")
        ax.set_title(short_dataset(ds), fontsize=9)
        ax.set_xlabel("index-only memory (bytes/key)")
        ax.set_ylabel("median lookup (ns/query)")
        ax.legend(frameon=False, fontsize=7, loc="best")
    for di in range(len(datasets), 4):
        axes.flat[di].set_visible(False)
    fig.suptitle("Memory--latency sweep, tuning split (seed 777, 10M prefixes, "
                 "existing queries)", fontsize=10)
    fig.tight_layout(rect=(0, 0, 1, 0.96))
    _save(fig, path)


def plot_break_even_curves(summary: pd.DataFrame, cases: dict, path: Path) -> None:
    """Build-time break-even curves from measured medians (full N).

    Cumulative cost C(Q) = build_ms + Q * lat_ns * 1e-6 [ms], with build
    and latency medians from the held-out full-N run (seed 42, existing
    queries, main configurations: binary, PGM eps=64, RMI B=16384/binary).
    Crossings with binary are marked where case_studies.json reports a
    break-even at full N; families that never break even (slower per query)
    stay above the binary curve. The curves are a linear model over the
    measured medians, not new measurements.
    """
    import matplotlib.pyplot as plt
    lat = "lookup_ns_per_query_median"
    MAIN_CFG = {
        "binary": "binary",
        "pgm": "eps=64;actual_eps=64",
        "rmi": "buckets=16384;mode=binary",
    }
    COLORS = {"binary": "#000000", "pgm": "#009E73", "rmi": "#D55E00"}
    if summary.empty or lat not in summary.columns:
        return _placeholder(path, "Break-even curves")
    s = summary[summary["query_kind"] == "existing"].copy()
    if s.empty:
        return _placeholder(path, "Break-even curves")
    full_n = s.groupby("dataset")["n"].max()
    be = {}
    for x in (cases or {}).get("break_even_table", []):
        if x.get("query_kind") != "existing":
            continue
        be[(x.get("dataset"), x.get("n"), x.get("learned_index"))] = \
            x.get("break_even_queries")
    datasets = sorted(s["dataset"].astype(str).unique(), key=short_dataset)
    q = np.logspace(3, 9, 240)
    fig, axes = plt.subplots(2, 2, figsize=(6.9, 5.4), squeeze=False)
    for di, ds in enumerate(datasets[:4]):
        ax = axes.flat[di]
        n_full = int(full_n.get(ds, 0))
        drew = False
        for index, cfg in MAIN_CFG.items():
            r = s[(s["dataset"] == ds) & (s["n"] == n_full)
                  & (s["index"] == index) & (s["config"] == cfg)]
            if r.empty:
                continue
            build = float(r["build_ms_median"].iloc[0])
            l_ns = float(r[lat].iloc[0])
            if not (build > 0 and l_ns > 0):
                continue
            ax.plot(q, build + q * l_ns * 1e-6, color=COLORS[index],
                    linewidth=1.4, label=index)
            drew = True
            if index != "binary":
                q_star = be.get((ds, n_full, index))
                if q_star is not None and 1e3 <= float(q_star) <= 1e9:
                    ax.axvline(float(q_star), color=COLORS[index],
                               linestyle=":", linewidth=1.0, alpha=0.8)
                    ax.annotate(f"q*={float(q_star):.2e}",
                                (float(q_star), ax.get_ylim()[1]),
                                textcoords="offset points", xytext=(3, -10),
                                fontsize=7, color=COLORS[index])
        ax.set_xscale("log")
        ax.set_yscale("log")
        ax.set_title(f"{short_dataset(ds)} (N={n_full:,})", fontsize=9)
        ax.set_xlabel("query volume Q")
        ax.set_ylabel("cumulative cost (ms)")
        if drew:
            ax.legend(frameon=False, fontsize=7, loc="upper left")
    for di in range(len(datasets), 4):
        axes.flat[di].set_visible(False)
    fig.suptitle("Break-even curves: C(Q) = build + Q x latency "
                 "(measured medians, full $N$)", fontsize=10)
    fig.tight_layout(rect=(0, 0, 1, 0.96))
    _save(fig, path)


def plot_latency_by_dataset(summary, path: Path) -> None:
    import matplotlib.pyplot as plt
    lat = "lookup_ns_per_query_median"
    if summary.empty or lat not in summary.columns:
        return _placeholder(path, "Median latency by dataset")
    s = _largest_n_primary(summary).copy()
    s = s[s[lat] > 0]
    if s.empty:
        return _placeholder(path, "Median latency by dataset")
    # Best (minimum median) config per (dataset, index).
    best = (s.sort_values(lat)
            .drop_duplicates(subset=["dataset", "index"], keep="first"))
    datasets = sorted(best["dataset"].astype(str).unique())
    indices = sorted(best["index"].astype(str).unique())
    colors = _index_colors(indices)
    x = np.arange(len(datasets))
    width = min(0.8 / max(1, len(indices)), 0.25)
    fig, ax = plt.subplots(figsize=(6.5, 4.2))
    for i, idx_name in enumerate(indices):
        vals = []
        for ds in datasets:
            row = best[(best["dataset"] == ds) & (best["index"] == idx_name)]
            vals.append(float(row[lat].iloc[0]) if not row.empty else np.nan)
        ax.bar(x + i * width, vals, width=width, color=colors.get(idx_name, PALETTE[0]),
               label=idx_name, edgecolor="white", linewidth=0.5)
    ax.set_xticks(x + width * (len(indices) - 1) / 2)
    ax.set_xticklabels([short_dataset(ds) for ds in datasets],
                       rotation=0, ha="center")
    ax.set_yscale("log")
    finite_vals = [v for v in best[lat].tolist() if pd.notna(v) and v > 0]
    if finite_vals:
        ax.set_ylim(bottom=min(finite_vals) * 0.7)
    ax.set_ylabel("Median lookup (ns/query, log scale)")
    ax.set_title("Median latency by dataset (best config, largest $N$)")
    ax.legend(frameon=False)
    _save(fig, path)


def plot_ablation(summary, path: Path, kind: str) -> None:
    """Tuning-sweep plot at n=10^7 (existing queries), NOT largest N.

    The tuning grids live at the 10M prefix (seed 777): PGM eps in
    {4,16,64,256,1024}; RMI buckets in {1024,16384,262144} x
    {binary,linear} (both last-mile series shown). At largest N only the
    single main config exists, so the old largest-N selection plotted one
    point per dataset.
    """
    import matplotlib.pyplot as plt
    import matplotlib.ticker as mticker
    lat = "lookup_ns_per_query_median"
    title = ("PGM $\\varepsilon$ ablation" if kind == "pgm"
             else "RMI second-stage ablation")
    if summary.empty or lat not in summary.columns:
        return _placeholder(path, title)
    pred = is_pgm_like if kind == "pgm" else is_rmi_like
    mask = summary.apply(lambda r: pred(r.get("index"), r.get("config")), axis=1)
    s = summary[mask & (summary[lat] > 0)].copy()
    if "n" in s.columns:
        s = s[s["n"] == 10_000_000]
    if "query_kind" in s.columns:
        s = s[s["query_kind"] == "existing"]
    if s.empty:
        return _placeholder(path, title)
    s["param"] = [parse_param(f"{r.get('index')} {r.get('config')}",
                             PGM_EPS_PATTERNS if kind == "pgm"
                             else RMI_MODEL_PATTERNS)
                  for _, r in s.iterrows()]
    if kind == "pgm":
        s = s[s["param"].isin([4, 16, 64, 256, 1024])]
    else:
        s["mode"] = [parse_rmi_mode(r.get("config")) for _, r in s.iterrows()]
        s = s[s["param"].isin([1024, 16384, 262144])
              & s["mode"].isin(["binary", "linear"])]
    if s.empty:
        return _placeholder(path, title)
    datasets = sorted(s["dataset"].astype(str).unique())
    colors = {ds: PALETTE[i % len(PALETTE)] for i, ds in enumerate(datasets)}
    fig, ax = plt.subplots(figsize=(6.5, 4.2))
    if kind == "pgm":
        for ds in datasets:
            sub = s[s["dataset"] == ds]
            agg = sub.groupby("param")[lat].median().reset_index()
            ax.plot(agg["param"], agg[lat], marker="o", color=colors[ds],
                    label=short_dataset(ds))
        ax.set_xscale("log")
        ax.set_xticks([4, 16, 64, 256, 1024])
        ax.xaxis.set_major_formatter(mticker.ScalarFormatter())
        ax.set_xlim(3, 1500)
        ax.set_xlabel("PGM $\\varepsilon$")
    else:
        styles = {"binary": ("-", "o"), "linear": ("--", "s")}
        for ds in datasets:
            for mode in ("binary", "linear"):
                sub = s[(s["dataset"] == ds) & (s["mode"] == mode)]
                if sub.empty:
                    continue
                agg = sub.groupby("param")[lat].median().reset_index()
                ls, mk = styles[mode]
                ax.plot(agg["param"], agg[lat], marker=mk, linestyle=ls,
                        color=colors[ds], label=f"{short_dataset(ds)}/{mode}")
        ax.set_xscale("log")
        ax.set_xticks([1024, 16384, 262144])
        ax.xaxis.set_major_formatter(mticker.ScalarFormatter())
        ax.set_xlim(800, 350000)
        ax.set_xlabel("RMI buckets")
    ax.set_yscale("log")
    ax.set_ylabel("Median lookup (ns/query)")
    ax.set_title(title + " ($N=10^7$, existing queries)")
    ax.legend(frameon=False, ncol=2)
    _save(fig, path)


# --------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------

def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    root_default = repo_root()
    parser.add_argument("--root", type=Path, default=root_default,
                        help="repo root (default: parent of scripts/)")
    parser.add_argument("--results-dir", type=Path, default=None,
                        help="raw CSV dir (default: <root>/results)")
    parser.add_argument("--proofs-dir", type=Path, default=None,
                        help="proofs output dir (default: <root>/artifacts/proofs)")
    parser.add_argument("--paper-dir", type=Path, default=None,
                        help="paper output dir (default: <root>/paper)")
    parser.add_argument("--case-studies-raw", type=Path, default=None,
                        help="raw case-study JSON (default: <results-dir>/case_studies_raw.json)")
    args = parser.parse_args(argv)

    root = args.root
    results_dir = args.results_dir or (root / "results")
    proofs_dir = args.proofs_dir or (root / "artifacts" / "proofs")
    paper_dir = args.paper_dir or (root / "paper")
    raw_path = args.case_studies_raw or (results_dir / "case_studies_raw.json")
    for d in (results_dir, proofs_dir, paper_dir / "tables", paper_dir / "figures"):
        d.mkdir(parents=True, exist_ok=True)

    df = load_results(results_dir)
    summary = summarize(df)
    summary_path = results_dir / "summary.csv"
    summary.to_csv(summary_path, index=False)

    wilcoxon = wilcoxon_comparisons(df)
    wilcoxon_path = proofs_dir / "wilcoxon_stats.csv"
    wilcoxon.to_csv(wilcoxon_path, index=False)

    fits = scaling_fits(summary)
    fits_path = proofs_dir / "scaling_fits.json"
    fits_path.write_text(json.dumps(fits, indent=2, default=_jsonable) + "\n",
                         encoding="utf-8")

    cases = case_studies(summary, wilcoxon, raw_path)
    # JSON payload has pandas/numpy scalars in places; normalise via dumps.
    cases_path = proofs_dir / "case_studies.json"
    cases_path.write_text(
        json.dumps(cases, indent=2, default=lambda o: _jsonable(o) if not isinstance(o, (str, int, float, bool, list, dict)) else o) + "\n",
        encoding="utf-8")

    tables_dir = paper_dir / "tables"
    write_main_table(summary, wilcoxon, tables_dir / "main_results.tex")
    write_ablation_table(summary, tables_dir / "ablation_pgm.tex", "pgm")
    write_ablation_table(summary, tables_dir / "ablation_rmi.tex", "rmi")

    setup_plot_style()
    figures_dir = paper_dir / "figures"
    plot_scaling(summary, figures_dir / "scaling.pdf")
    plot_pareto(summary, figures_dir / "pareto.pdf")
    plot_pareto_sweep(summary, figures_dir / "pareto_sweep.pdf")
    plot_break_even_curves(summary, cases, figures_dir / "break_even_curves.pdf")
    plot_ablation(summary, figures_dir / "ablation_pgm.pdf", "pgm")
    plot_ablation(summary, figures_dir / "ablation_rmi.pdf", "rmi")
    plot_latency_by_dataset(summary, figures_dir / "latency_by_dataset.pdf")

    print(f"analyze.py: rows={len(df)} summary_groups={len(summary)} "
          f"wilcoxon_pairs={len(wilcoxon)}")
    print(f"  summary     -> {summary_path}")
    print(f"  wilcoxon    -> {wilcoxon_path}")
    print(f"  scaling     -> {fits_path}")
    print(f"  case studies-> {cases_path}")
    print(f"  tables      -> {tables_dir}")
    print(f"  figures     -> {figures_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
