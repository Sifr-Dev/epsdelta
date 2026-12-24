#!/usr/bin/env python3
"""Aggregate the fence experiment receipts.

Reads artifacts/proofs/frontier/fence/tail_<ds>_r<rep>.json,
front_{fenced,plain}_<ds>_r<rep>.json, stages_<ds>.json and fence_window.json.
Writes fence_summary.json with the host block and per-arm medians/IQR over
rep-dependent runs, plus paired binary-minus-RMI p50 deltas.
"""
import glob
import json
import os
import statistics
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIR = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "artifacts/proofs/frontier/fence")


def q(vals, p):
    vals = sorted(vals)
    if not vals:
        return float("nan")
    idx = p * (len(vals) - 1)
    lo = int(idx)
    hi = min(lo + 1, len(vals) - 1)
    return vals[lo] + (vals[hi] - vals[lo]) * (idx - lo)


def summ(vals):
    return {
        "n": len(vals),
        "median": q(vals, 0.5),
        "q1": q(vals, 0.25),
        "q3": q(vals, 0.75),
        "iqr": q(vals, 0.75) - q(vals, 0.25),
        "values": vals,
    }


def main():
    win = json.load(open(os.path.join(DIR, "fence_window.json")))
    ds_list = win.get("datasets", "fb osm_cellids").split()
    out = {
        "schema": "epsdelta.frontier.fence.summary/1",
        "host": win,
        "datasets": {},
        "oracle_mismatches_total": 0,
    }

    for ds in ds_list:
        arms = {}
        # Tail verifier arms A (lfence) and D (plain).
        for arm, key in (("A_tail_lfence", "serialized_lfence_rdtsc"),
                         ("D_tail_plain", "serialized_rdtsc_plain")):
            recs = []
            for p in sorted(glob.glob(os.path.join(DIR, f"tail_{ds}_r*.json"))):
                d = json.load(open(p))
                rep = int(p.rsplit("_r", 1)[1].split(".")[0])
                for r in d["results"]:
                    if r["query_kind"] != "existing":
                        continue
                    if r["index"] not in ("binary", "rmi"):
                        continue
                    out["oracle_mismatches_total"] += int(r.get("verify_mismatches", 0))
                    recs.append({
                        "rep": rep,
                        "index": r["index"],
                        "p50": r[key]["p50"],
                        "p99": r[key]["p99"],
                        "mean": r[key]["mean"],
                        "n": r["n"],
                    })
            arms[arm] = recs

        # Frontier arms B (fenced) and C (plain timer).
        for arm, mode in (("B_frontier_fenced", "fenced"),
                          ("C_frontier_plain", "plain")):
            recs = []
            for p in sorted(glob.glob(os.path.join(DIR, f"front_{mode}_{ds}_r*.json"))):
                d = json.load(open(p))
                rep = int(p.rsplit("_r", 1)[1].split(".")[0])
                out["oracle_mismatches_total"] += int(
                    d.get("metadata", {}).get("oracle_mismatches", 0))
                for r in d.get("records", []):
                    if r.get("kind") != "existing":
                        continue
                    if r.get("shape") != "serialized" or int(r.get("k", 0)) != 1:
                        continue
                    recs.append({
                        "rep": rep,
                        "index": r["index"],
                        "p50": r["p50_ns"],
                        "p99": r["p99_ns"],
                        "mean": r["mean_ns"],
                        "n": r["n"],
                    })
            arms[arm] = recs

        arm_summary = {}
        for arm, recs in arms.items():
            per = {}
            for idx in ("binary", "rmi"):
                sel = [r for r in recs if r["index"] == idx]
                per[idx] = {
                    "p50": summ([r["p50"] for r in sel]),
                    "p99": summ([r["p99"] for r in sel]),
                    "mean": summ([r["mean"] for r in sel]),
                }
            # Paired within-rep binary-minus-RMI p50 delta.
            by_rep = {}
            for r in recs:
                by_rep.setdefault(r["rep"], {})[r["index"]] = r["p50"]
            deltas = [v["binary"] - v["rmi"] for _, v in sorted(by_rep.items())
                      if "binary" in v and "rmi" in v]
            arm_summary[arm] = {
                "binary": per.get("binary", {}),
                "rmi": per.get("rmi", {}),
                "paired_delta_p50_binary_minus_rmi": summ(deltas),
            }
        out["datasets"][ds] = {
            "n": recs[0]["n"] if arms.get("A_tail_lfence") else 200000000,
            "queries": win.get("queries_per_kind"),
            "arms": arm_summary,
        }

    # TSC and oracle blocks from the raw receipts.
    tscs = []
    for p in glob.glob(os.path.join(DIR, "*.json")):
        if p.endswith("fence_summary.json") or p.endswith("fence_window.json"):
            continue
        try:
            d = json.load(open(p))
        except Exception:
            continue
        t = None
        if isinstance(d.get("timer"), dict):
            t = d["timer"].get("tsc_ghz")
        elif isinstance(d.get("protocol"), dict):
            t = d.get("protocol", {}).get("timer", {}).get("tsc_ghz")
        if t:
            tscs.append(float(t))
    out["host"]["tsc_ghz"] = statistics.median(tscs) if tscs else None
    out["host"]["tsc_ghz_receipts"] = len(tscs)

    with open(os.path.join(DIR, "fence_summary.json"), "w") as f:
        json.dump(out, f, indent=1)

    print("arm".ljust(22), "dataset".ljust(12),
          "bin p50".rjust(9), "rmi p50".rjust(9),
          "delta(b-r)".rjust(11), "delta IQR".rjust(10))
    order = ["A_tail_lfence", "B_frontier_fenced", "C_frontier_plain", "D_tail_plain"]
    for ds in out["datasets"]:
        a = out["datasets"][ds]["arms"]
        for arm in order:
            if arm not in a:
                continue
            b = a[arm]["binary"]["p50"]
            r = a[arm]["rmi"]["p50"]
            dd = a[arm]["paired_delta_p50_binary_minus_rmi"]
            print(arm.ljust(22), ds.ljust(12),
                  f"{b['median']:.1f}".rjust(9), f"{r['median']:.1f}".rjust(9),
                  f"{dd['median']:.1f}".rjust(11), f"{dd['iqr']:.1f}".rjust(10))
    print("oracle mismatches total:", out["oracle_mismatches_total"])


if __name__ == "__main__":
    sys.exit(main())
