#!/usr/bin/env python3
"""Turn Track B receipts into the tables quoted in docs/frontier_track_b.md.

Everything here is derived from the receipt JSON only: per-repetition records
are used for paired A/B ratios (same repetition, same window), and the
medians come from the per-group summaries the harness wrote. No number is
recomputed from a different run.

Usage:
  python3 analyze.py sweep_fb_n50m.json [more.json ...]
  python3 analyze.py --paired base.json other.json
"""
import json
import sys
from statistics import median


def load(path):
    with open(path) as f:
        return json.load(f)


def records(doc):
    return doc.get("records", [])


def group(recs, key):
    """key -> list of record dicts."""
    out = {}
    for r in recs:
        k = key(r)
        out.setdefault(k, []).append(r)
    return out


def med(vals):
    return median(vals) if vals else float("nan")


def fmt(v, nd=1):
    if v != v:
        return "--"
    return f"{v:.{nd}f}"


def main_table(doc, kind, kernels=None, ks=None):
    recs = records(doc)
    by = group(recs, lambda r: (r["kernel"], r["k"], r["kind"]))
    all_kernels = []
    for r in recs:
        if r["kernel"] not in all_kernels:
            all_kernels.append(r["kernel"])
    if kernels:
        all_kernels = [k for k in all_kernels if k in kernels]
    all_ks = sorted({r["k"] for r in recs}) if ks is None else ks
    lines = []
    header = "| kernel | " + " | ".join(f"k={k} ns" for k in all_ks) + " |"
    header += " " + " | ".join(f"k={k} q/ms" for k in all_ks) + " |"
    lines.append(header)
    lines.append("| --- |" + " --- |" * (2 * len(all_ks)))
    for kern in all_kernels:
        lat = []
        tput = []
        for k in all_ks:
            rs = by.get((kern, k, kind), [])
            lat.append(fmt(med([r["mean_ns"] for r in rs])))
            tp = med([r["throughput_q_per_ns"] * 1e6 for r in rs])
            tput.append(fmt(tp, 0))
        lines.append(f"| `{kern}` | " + " | ".join(lat) + " | " + " | ".join(tput) + " |")
    return "\n".join(lines)


def p50_p99_table(doc, kind, kernels, ks):
    recs = records(doc)
    by = group(recs, lambda r: (r["kernel"], r["k"], r["kind"]))
    lines = ["| kernel | k | p50 ns (IQR) | p99 ns | throughput q/ms (IQR) |",
             "| --- | --- | --- | --- | --- |"]
    for kern in kernels:
        for k in ks:
            rs = by.get((kern, k, kind), [])
            if not rs:
                continue
            p50 = sorted(r["p50_ns"] for r in rs)
            p99 = med([r["p99_ns"] for r in rs])
            tp = sorted(r["throughput_q_per_ns"] * 1e6 for r in rs)
            iqr = (p50[-1] - p50[0]) if len(p50) > 1 else 0.0
            tiqr = (tp[-1] - tp[0]) if len(tp) > 1 else 0.0
            lines.append(
                f"| `{kern}` | {k} | {fmt(med(p50))} ({fmt(iqr)}) | {fmt(p99)} | "
                f"{fmt(med(tp), 0)} ({fmt(tiqr, 0)}) |")
    return "\n".join(lines)


def paired_ratio(doc, kind, num, den, ks):
    """Per-repetition paired ratio num/den inside each window (throughput)."""
    recs = records(doc)
    by = group(recs, lambda r: (r["kernel"], r["k"], r["kind"], r["rep"]))
    lines = ["| k | " + " | ".join(f"{a} / {b}" for a, b in [(num, den)]) + " |", "| --- | --- |"]
    for k in ks:
        ratios = []
        for rep in range(64):
            a = by.get((num, k, kind, rep))
            b = by.get((den, k, kind, rep))
            if a and b and b[0]["throughput_q_per_ns"] > 0:
                ratios.append(a[0]["throughput_q_per_ns"] / b[0]["throughput_q_per_ns"])
        if ratios:
            lines.append(f"| {k} | {fmt(med(ratios), 3)} (min {fmt(min(ratios), 3)}, "
                         f"max {fmt(max(ratios), 3)}, n={len(ratios)}) |")
    return "\n".join(lines)


def phase_table(doc, kind, kernels=None):
    recs = records(doc)
    by = group(recs, lambda r: (r["kernel"], r["k"], r["kind"]))
    lines = ["| kernel | k | model ns/q | prefetch ns/q | last-mile ns/q | win lines/q | "
             "prefetches/q | dedup hits | fallbacks |",
             "| --- | --- | --- | --- | --- | --- | --- | --- | --- |"]
    for (kern, k, kd), rs in sorted(by.items()):
        if kd != kind:
            continue
        if kernels and kern not in kernels:
            continue
        if rs[0]["engine"] != "phased":
            continue
        checked = sum(max(1, r["count"]) for r in rs)
        lines.append(
            f"| `{kern}` | {k} | {fmt(med([r['model_ns_per_q'] for r in rs]))} | "
            f"{fmt(med([r['prefetch_ns_per_q'] for r in rs]))} | "
            f"{fmt(med([r['lastmile_ns_per_q'] for r in rs]))} | "
            f"{fmt(sum(r['window_lines'] for r in rs) / checked)} | "
            f"{fmt(sum(r['prefetches'] for r in rs) / checked)} | "
            f"{sum(r['dedup_hits'] for r in rs)} | "
            f"{sum(r['fallbacks'] for r in rs)} |")
    return "\n".join(lines)


def noise_floor(doc, kind):
    """Identical code measured at several loop positions (plain kernels)."""
    recs = records(doc)
    by = group(recs, lambda r: (r["kernel"], r["k"], r["kind"]))
    lines = []
    for kern in sorted({r["kernel"] for r in recs}):
        if recs[0] and by.get((kern, 1, kind)) and by[(kern, 1, kind)][0]["engine"] != "plain":
            continue
        means = [med([r["mean_ns"] for r in by[(kern, k, kind)]]) for k in sorted(
            {r["k"] for r in recs}) if by.get((kern, k, kind))]
        if len(means) > 1:
            lo, hi = min(means), max(means)
            lines.append(f"| `{kern}` | {fmt(med(means))} | {fmt(lo)} | {fmt(hi)} | "
                         f"{100.0 * (hi - lo) / med(means):.1f}% |")
    return ("| kernel (plain, same code every k) | median ns | min | max | spread |\n"
            "| --- | --- | --- | --- | --- |\n" + "\n".join(lines))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    if sys.argv[1] == "--paired":
        doc = load(sys.argv[2])
        print(paired_ratio(doc, "existing", sys.argv[3], sys.argv[4], [1, 2, 4, 8, 16, 32]))
        sys.exit(0)
    for path in sys.argv[1:]:
        doc = load(path)
        md = doc["metadata"]
        print(f"### {path}")
        print(f"dataset {md['dataset']} n={md['n']} reps={md['reps']} queries={md['queries_per_kind']} "
              f"oracle_checked={md['oracle_checked']} mismatches={md['oracle_mismatches']} "
              f"valid={md['valid']} gov={md['governor_before']} epp={md['epp_before']} "
              f"load_before={md.get('loadavg_before')} load_after={md.get('loadavg_after')}")
        print()
        for kind in ("existing", "missing"):
            print(f"**{kind}**")
            print(main_table(doc, kind))
            print()
        print("**phase breakdown (existing)**")
        print(phase_table(doc, "existing"))
        print()
