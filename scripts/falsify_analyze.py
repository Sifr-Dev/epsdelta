#!/usr/bin/env python3
"""falsify_analyze: turn falsification receipts into paired per-window tables.

Reads receipts written by the committed harnesses (epsdelta_frontier,
epsdelta_frontier_kernels) and by scripts/falsify_skew.cpp, and emits

  * per-window, per-k paired throughput ratios (medians over the repetition
    records inside that window, which is what "paired inside one window" means
    for these harnesses),
  * the cross-window median, IQR and min/max of that ratio,
  * a markdown table for the write-up.

No value here is typed in by hand; everything is re-read from receipts.
"""
import argparse
import json
import statistics as st
from pathlib import Path

SHAPES = ("serialized", "batch")


def load(path):
    with open(path) as fh:
        return json.load(fh)


def harness_series(doc, shape, kind, index):
    """k -> list of per-repetition throughputs (q/ms) for one index."""
    out = {}
    for rec in doc["records"]:
        if rec["shape"] != shape or rec["kind"] != kind:
            continue
        if rec["index"] != index:
            continue
        out.setdefault(rec["k"], []).append(rec["throughput_q_per_ns"] * 1e6)
    return out


def harness_series_any(doc, shape, kind):
    """index -> k -> per-rep throughputs."""
    out = {}
    for rec in doc["records"]:
        if rec["shape"] != shape or rec["kind"] != kind:
            continue
        out.setdefault(rec["index"], {}).setdefault(rec["k"], []).append(
            rec["throughput_q_per_ns"] * 1e6)
    return out


def kernel_series(doc, kind, kernel):
    out = {}
    for rec in doc["records"]:
        if rec["kind"] != kind or rec["kernel"] != kernel:
            continue
        out.setdefault(rec["k"], []).append(rec["throughput_q_per_ns"] * 1e6)
    return out


def driver_series(doc, index):
    out = {}
    for rec in doc["rows"]:
        if rec["index"] != index:
            continue
        out.setdefault(rec["k"], []).append(rec["q_per_ms"])
    return out


def med(xs):
    return st.median(xs) if xs else float("nan")


def iqr(xs):
    if len(xs) < 2:
        return 0.0
    s = sorted(xs)
    q1 = st.median(s[: len(s) // 2])
    q3 = st.median(s[(len(s) + 1) // 2:])
    return q3 - q1


def ratio_table(windows, num, den, kind, shape_or_none, source):
    """windows: list of (name, doc). Returns rows and per-window ratios."""
    per_window = {}
    for name, doc in windows:
        if source == "harness":
            n_s = harness_series(doc, shape_or_none, kind, num)
            d_s = harness_series(doc, shape_or_none, kind, den)
        elif source == "kernel":
            n_s = kernel_series(doc, kind, num)
            d_s = kernel_series(doc, kind, den)
        else:
            n_s = driver_series(doc, num)
            d_s = driver_series(doc, den)
        ratios = {}
        th_n = {}
        th_d = {}
        for k in sorted(set(n_s) & set(d_s)):
            a, b = med(n_s[k]), med(d_s[k])
            ratios[k] = a / b if b else float("nan")
            th_n[k] = a
            th_d[k] = b
        per_window[name] = {"ratio": ratios, "num": th_n, "den": th_d,
                            "n_ratio": {k: (med(n_s[k]) / x if x else float("nan"))
                                        for k in ratios
                                        for x in [med(n_s[k])]},
                            "noisy": doc.get("metadata", {}).get("valid", True)}
    return per_window


def summarize(per_window):
    ks = sorted({k for w in per_window.values() for k in w["ratio"]})
    table = []
    for k in ks:
        vals = [w["ratio"][k] for w in per_window.values() if k in w["ratio"]]
        vals = [v for v in vals if v == v]
        table.append({
            "k": k,
            "windows": len(vals),
            "median": med(vals),
            "min": min(vals) if vals else float("nan"),
            "max": max(vals) if vals else float("nan"),
            "iqr": iqr(vals),
            "all_above_1": all(v > 1.0 for v in vals) if vals else False,
            "all_below_1": all(v < 1.0 for v in vals) if vals else False,
        })
    return table


def fmt(x, nd=3):
    if x != x:
        return "n/a"
    return f"{x:.{nd}f}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kind", default="existing")
    ap.add_argument("--shape", default="serialized")
    ap.add_argument("--source", default="harness", choices=("harness", "kernel", "driver"))
    ap.add_argument("--num", required=True)
    ap.add_argument("--den", required=True)
    ap.add_argument("--label", default="")
    ap.add_argument("receipts", nargs="+", help="receipt paths, one per window, in order")
    args = ap.parse_args()

    windows = [(Path(p).stem, load(p)) for p in args.receipts]
    pw = ratio_table(windows, args.num, args.den, args.kind,
                     args.shape if args.source == "harness" else None, args.source)
    ks = sorted({k for w in pw.values() for k in w["ratio"]})
    print(f"### {args.label or (args.num + ' / ' + args.den)}  "
          f"(kind={args.kind}, shape={args.shape}, source={args.source})")
    print()
    head = "| window | " + " | ".join(f"k={k}" for k in ks) + " |"
    print(head)
    print("| --- |" + " --- |" * len(ks))
    for name, w in pw.items():
        cells = [fmt(w["ratio"].get(k, float("nan"))) for k in ks]
        print(f"| {name} | " + " | ".join(cells) + " |")
    tab = summarize(pw)
    print("| **median** | " + " | ".join("**" + fmt(r["median"]) + "**" for r in tab) + " |")
    print("| min | " + " | ".join(fmt(r["min"]) for r in tab) + " |")
    print("| max | " + " | ".join(fmt(r["max"]) for r in tab) + " |")
    print("| IQR | " + " | ".join(fmt(r["iqr"]) for r in tab) + " |")
    print("| same sign every window | " +
          " | ".join("yes" if (r["all_above_1"] or r["all_below_1"]) else "no" for r in tab) + " |")
    print()
    print("absolute medians (q/ms), numerator then denominator:")
    for name, w in pw.items():
        print(f"- {name}: " + ", ".join(
            f"k={k}: {fmt(w['num'].get(k, float('nan')),1)} vs {fmt(w['den'].get(k, float('nan')),1)}"
            for k in ks))
    out = {"label": args.label, "kind": args.kind, "shape": args.shape,
           "source": args.source, "num": args.num, "den": args.den,
           "per_window": {n: {str(k): v for k, v in w["ratio"].items()} for n, w in pw.items()},
           "summary": tab,
           "absolute": {n: {"num": {str(k): v for k, v in w["num"].items()},
                            "den": {str(k): v for k, v in w["den"].items()}}
                        for n, w in pw.items()}}
    Path("artifacts/proofs/frontier/falsify/analysis").mkdir(parents=True, exist_ok=True)
    tag = (args.label or f"{args.num}_vs_{args.den}").replace(" ", "_").replace("/", "_")
    with open(f"artifacts/proofs/frontier/falsify/analysis/{tag}.json", "w") as fh:
        json.dump(out, fh, indent=1)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
