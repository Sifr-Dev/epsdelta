#!/usr/bin/env python3
"""Measurement 1 of the close-out: RMI bucket reconciliation at B=16384.

Reads two harness receipts (one dataset each) produced by

  epsdelta_frontier --indexes binary,rmi --k 1,32 --shapes serialized,batch
                    --rmi-buckets 16384 --reps 5

and prints, per dataset, per shape and per k: p50, mean, p99 for binary and
RMI, the paired per-repetition difference binary - RMI on p50 and on mean, the
median paired difference with its IQR, and both the median-of-medians ratio and
the median paired ratio.

Every pair is interleaved inside one window: the harness re-measures both
indexes inside each repetition cycle, and repetitions alternate order, so a
paired delta is a within-window quantity and is never compared across windows.
"""
import argparse
import json
import re
import statistics
import sys

SHAPES = ("serialized", "batch")
KS = (1, 32)


def load(path):
    with open(path) as fh:
        return json.load(fh)


def per_rep(rec, shape, index, k):
    cells = [r for r in rec["records"]
             if r["shape"] == shape and r["index"] == index and r["k"] == k
             and r["kind"] == "existing"]
    return sorted(cells, key=lambda r: r["rep"])


def medians(rec, shape, index, k):
    for s in rec["summary"]:
        if (s["shape"] == shape and s["index"] == index and s["k"] == k
                and s["kind"] == "existing"):
            return s
    return None


def q(vals):
    s = sorted(vals)
    n = len(s)
    if n == 0:
        return None
    m = statistics.median(s)
    q1 = statistics.median(s[: n // 2])
    q3 = statistics.median(s[(n + 1) // 2:])
    return dict(median=m, q1=q1, q3=q3, iqr=q3 - q1,
                iqr_rel=(q3 - q1) / m if m else None, n=n)


def dataset_block(rec):
    meta = rec["metadata"]
    buckets = None
    for ix in meta.get("indexes", []):
        m = re.search(r"b=(\d+)", ix.get("label", ""))
        if m:
            buckets = int(m.group(1))
    out = dict(dataset=meta["dataset"], n=meta["n"],
               rmi_buckets=buckets,
               valid=meta.get("valid"), invalid_reason=meta.get("invalid_reason"),
               oracle_checked=meta.get("oracle_checked"),
               oracle_mismatches=meta.get("oracle_mismatches"),
               governor=meta.get("governor_before"), epp=meta.get("epp_before"),
               pinned_cpu=meta.get("pinned_cpu"),
               freq_khz_before=meta.get("freq_khz_before"),
               freq_khz_after=meta.get("freq_khz_after"),
               tsc_ghz=meta.get("tsc_ghz"),
               loadavg_before=meta.get("loadavg_before"),
               loadavg_after=meta.get("loadavg_after"),
               max_competitor_pcpu_before=meta.get("max_competitor_pcpu_before"),
               indexes=meta.get("indexes"),
               git_sha=meta.get("git_sha"), timestamp=meta.get("timestamp"),
               queries_per_kind=meta["queries_per_kind"], reps=meta["reps"],
               seed=meta["seed"], rows={})
    for shape in SHAPES:
        for k in KS:
            b = per_rep(rec, shape, "binary", k)
            r = per_rep(rec, shape, "rmi", k)
            if not b or not r:
                continue
            pairs = [(x, y) for x, y in zip(b, r)]
            d_p50 = [x["p50_ns"] - y["p50_ns"] for x, y in pairs]
            d_mean = [x["mean_ns"] - y["mean_ns"] for x, y in pairs]
            r_p50 = [x["p50_ns"] / y["p50_ns"] for x, y in pairs]
            bm = medians(rec, shape, "binary", k)
            rm = medians(rec, shape, "rmi", k)
            row = dict(
                shape=shape, k=k,
                binary=dict(p50=bm["p50_ns_median"], mean=bm["mean_ns_median"],
                            p99=bm["p99_ns_median"], iqr_rel=bm["iqr_rel"],
                            noisy=bm["noisy"], probes=bm.get("probes")),
                rmi=dict(p50=rm["p50_ns_median"], mean=rm["mean_ns_median"],
                         p99=rm["p99_ns_median"], iqr_rel=rm["iqr_rel"],
                         noisy=rm["noisy"]),
                paired_delta_p50_ns=q(d_p50),
                paired_delta_mean_ns=q(d_mean),
                paired_ratio_p50=q(r_p50),
                ratio_of_medians_p50=bm["p50_ns_median"] / rm["p50_ns_median"],
                ratio_of_medians_mean=bm["mean_ns_median"] / rm["mean_ns_median"],
                per_rep_p50_binary=[x["p50_ns"] for x, y in pairs],
                per_rep_p50_rmi=[y["p50_ns"] for x, y in pairs],
            )
            out["rows"]["%s_k%d" % (shape, k)] = row
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--receipts", nargs="+", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    blocks = [dataset_block(load(p)) for p in args.receipts]
    summary = dict(schema="epsdelta.frontier.close.rmi/1", datasets=blocks)
    with open(args.out, "w") as fh:
        json.dump(summary, fh, indent=1)

    for blk in blocks:
        print("== %s n=%s B=%s reps=%d" % (blk["dataset"], blk["n"],
                                           blk["rmi_buckets"], blk["reps"]))
        print("%-11s %-3s | %9s %9s %9s | %9s %9s %9s | %8s %8s | %6s" % (
            "shape", "k", "bin_p50", "bin_mean", "bin_p99",
            "rmi_p50", "rmi_mean", "rmi_p99", "d_p50", "d_iqr", "ratio"))
        for shape in SHAPES:
            for k in KS:
                r = blk["rows"].get("%s_k%d" % (shape, k))
                if not r:
                    continue
                print("%-11s %-3d | %9.1f %9.1f %9.1f | %9.1f %9.1f %9.1f | "
                      "%8.1f %8.1f | %6.3f" % (
                          shape, k,
                          r["binary"]["p50"], r["binary"]["mean"], r["binary"]["p99"],
                          r["rmi"]["p50"], r["rmi"]["mean"], r["rmi"]["p99"],
                          r["paired_delta_p50_ns"]["median"],
                          r["paired_delta_p50_ns"]["iqr"],
                          r["ratio_of_medians_p50"]))
    print("wrote %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
