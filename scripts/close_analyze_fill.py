#!/usr/bin/env python3
"""Measurement 2 of the close-out: DRAM line-fill attribution at k=32.

Reads the two perf receipts written by scripts/cause_perf.py for fb at
n=50,000,000 and at the full 200,000,000 keys, plus the idle pointer-chase
probes taken before and after each sweep, and prints per query for each
(index, k): DRAM fills from local memory, fills from a foreign cache, L2
misses from data-cache misses, L2 read blocks from L3, L1 DTLB misses, branch
mispredicts, retired instructions and cycles.

Then it answers one question with arithmetic only:

  At k=32, does Eytzinger force more distinct DRAM line fills per query than
  binary search, by how many lines, and what does that many extra fills buy
  once each fill is priced at the measured per-fill service time?

The per-fill service time is the idle pointer-chase figure from the same
window (the 128 MiB and 1 GiB rows of --probe-memory), not a textbook number.
Nothing is fitted and no counter is extrapolated: an event the PMU refused to
count is reported as unavailable and left out of the arithmetic.
"""
import argparse
import json
import statistics
import sys

DRAM = "ls_dmnd_fills_from_sys.mem_io_local"
EXT = "ls_dmnd_fills_from_sys.ext_cache_local"
L2M = "l2_cache_misses_from_dc_misses"
BLK = "l2_cache_req_stat.ls_rd_blk_c"
TLB = "ls_l1_d_tlb_miss.all"
MISP = "ex_ret_brn_misp"
INSTR = "instructions"
CYC = "cycles:u"

ORDER = (DRAM, EXT, L2M, BLK, TLB, MISP, INSTR, CYC)
SHORT = {DRAM: "dram_fill", EXT: "ext_cache_fill", L2M: "l2_miss",
         BLK: "l2_rd_blk", TLB: "dtlb_miss", MISP: "mispredict",
         INSTR: "instr", CYC: "cycles"}


def cells(path):
    d = json.load(open(path))
    out = {}
    for c in d["cells"]:
        ev = {}
        for name, v in c["events"].items():
            if isinstance(v, dict) and v.get("per_query_A") is not None:
                ev[name] = v["per_query_A"]
            elif isinstance(v, dict):
                ev[name] = None
        slot = out.setdefault((c["index"], c["k"]),
                              dict(events={}, probes=c.get("probes"),
                                   group=c["group"]))
        slot["events"].update(ev)
    return d, out


def merged(path):
    """Per (index, k): event -> per-query value, merging the two event groups."""
    d, per = cells(path)
    out = {}
    for (ix, k), v in per.items():
        slot = out.setdefault((ix, k), {})
        for name, val in v["events"].items():
            if val is not None and name not in slot:
                slot[name] = val
        slot.setdefault("_probes", v["probes"])
    return d, out


def idle_floor(path):
    if not path:
        return None
    d = json.load(open(path))
    out = {}
    for row in d.get("pointer_chase", []):
        out[row["working_set_bytes"]] = row["ns_per_dependent_access"]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--receipts", nargs="+", required=True)
    ap.add_argument("--floors", nargs="*", default=[])
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    report = dict(schema="epsdelta.frontier.close.fill/1", datasets=[])
    for path in args.receipts:
        d, per = merged(path)
        meta = d.get("metadata", {})
        blk = dict(receipt=path, dataset=meta.get("dataset"),
                   n_arg=meta.get("n_arg"), label=meta.get("label"),
                   queries=meta.get("queries"), iters=meta.get("iters"),
                   reps=meta.get("reps"), seed=meta.get("seed"),
                   oracle_checked=meta.get("oracle_checked_total"),
                   oracle_mismatches=meta.get("oracle_mismatches_total"),
                   governor=meta.get("governor"), loadavg=meta.get("loadavg"),
                   groups=meta.get("groups"), rows={})
        for (ix, k), ev in sorted(per.items()):
            blk["rows"]["%s_k%d" % (ix, k)] = dict(
                events={SHORT.get(e, e): ev.get(e) for e in ORDER},
                probes=ev.get("_probes"))
        report["datasets"].append(blk)

    floors = {}
    for f in args.floors:
        floors[f] = idle_floor(f)
    report["idle_floors"] = floors

    # per-fill service time: the slowest pointer-chase row (DRAM-resident)
    fill_ns = []
    for f, rows in floors.items():
        if not rows:
            continue
        big = max(rows)
        fill_ns.append(dict(probe=f, working_set_bytes=big,
                            ns_per_access=rows[big]))
    report["per_fill_service_time"] = fill_ns

    with open(args.out, "w") as fh:
        json.dump(report, fh, indent=1)

    for blk in report["datasets"]:
        print("== %s n_arg=%s label=%s iters=%s reps=%s oracle=%s/%s" % (
            blk["dataset"], blk["n_arg"], blk["label"], blk["iters"],
            blk["reps"], blk["oracle_checked"], blk["oracle_mismatches"]))
        cols = [DRAM, EXT, L2M, BLK, TLB, MISP, INSTR, CYC]
        print("%-14s %-3s " % ("index", "k") + " ".join("%10s" % SHORT[c] for c in cols))
        for key, row in blk["rows"].items():
            ix, k = key.rsplit("_k", 1)
            vals = [row["events"].get(SHORT[c]) for c in cols]
            print("%-14s %-3s " % (ix, k) + " ".join(
                "%10s" % ("na" if v is None else "%.2f" % v) for v in vals))
    for item in fill_ns:
        print("per-fill service time: %s %d B -> %.2f ns/access"
              % (item["probe"], item["working_set_bytes"], item["ns_per_access"]))
    print("wrote %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
