#!/usr/bin/env python3
"""TASK 1 and TASK 2 driver: one counter window, both per-query definitions.

Every configuration is measured as a paired perf pair: a zero-iteration
"baseline" run that loads, builds and warms, and a measured run of the same
thing plus ITERS timed kernel passes. The delta divided by ITERS is what one
timed loop pass costs. That single quantity is then expressed under two
denominators, exactly the two the two prior threads used:

  definition A (concurrency sweep / scripts/frontier_model.py):  per_iter / queries
  definition B (falsification thread):                 per_iter / (queries*iters)

Both are reported from one raw count so the arithmetic is auditable. Nothing
here is fitted; no counter is massaged. Events that come back non-numeric are
recorded verbatim as "unavailable".

Interleaving: for each (group, k) the two indexes are measured A/B/A/B inside
the same repetition cycle, so the binary/eytzinger comparison is paired.
"""
import argparse
import json
import os
import statistics
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(REPO, "build", "epsdelta_frontier_kernels")
TMP_BASE = os.environ.get("EPSDELTA_SCRATCH", os.path.join(tempfile.gettempdir(), "epsdelta-cause-scratch"))

# Four events per group. Three was the committed safe size; four verified at
# 100.00% enabled on this PMU (measured on the benchmark host), five is where perf
# began dropping events. Page walks are the tlb_reload_*_l2_miss events: valid
# fills into the L1 DTLB ORIGINATING FROM THE PAGE TABLE WALKER, so an L2-TLB
# miss that actually touched page tables. tlb_reload *_l2_hit is an L2 TLB hit
# (no memory walk) and is recorded separately so the two are never conflated.
GROUPS = {
    "core": ["cycles:u", "instructions", "ex_ret_brn_misp",
             "l2_cache_misses_from_dc_misses"],
    "walk": ["ls_l1_d_tlb_miss.all",
             "ls_l1_d_tlb_miss.tlb_reload_4k_l2_miss",
             "ls_l1_d_tlb_miss.tlb_reload_2m_l2_miss",
             "ls_l1_d_tlb_miss.tlb_reload_coalesced_page_miss"],
    "fill": ["ls_dmnd_fills_from_sys.mem_io_local",
             "ls_dmnd_fills_from_sys.ext_cache_local",
             "ls_mab_alloc.all_allocations", "ls_not_halted_cyc"],
}

# Two groups of four that between them still carry every TASK 2 figure. Used at
# full N, where each baseline pays a kind of 200M keys and the trio above would
# not fit the window budget. Event membership is recorded per group so a reader
# can see exactly which events shared a counter group.
GROUPS_NARROW = {
    "abc": ["instructions", "ex_ret_brn_misp",
            "l2_cache_misses_from_dc_misses", "ls_l1_d_tlb_miss.all"],
    "cyc": ["cycles:u", "ls_dmnd_fills_from_sys.mem_io_local",
            "ls_l1_d_tlb_miss.tlb_reload_4k_l2_miss",
            "ls_l1_d_tlb_miss.tlb_reload_2m_l2_miss"],
}

# Close-out groups: the eight events the W8 brief names, split into two groups
# of four because a fifth event in an AMD group silently zeroes the group.
# "dram" carries the three fill counters plus the L2 read-block counter,
# "core4" carries cycles, retired instructions, mispredicts and L1 DTLB misses.
GROUPS_CLOSE = {
    "dram": ["ls_dmnd_fills_from_sys.mem_io_local",
             "ls_dmnd_fills_from_sys.ext_cache_local",
             "l2_cache_misses_from_dc_misses",
             "l2_cache_req_stat.ls_rd_blk_c"],
    "core4": ["cycles:u", "instructions", "ex_ret_brn_misp",
              "ls_l1_d_tlb_miss.all"],
}

PAGE_WALK_EVENTS = ("ls_l1_d_tlb_miss.tlb_reload_4k_l2_miss",
                    "ls_l1_d_tlb_miss.tlb_reload_2m_l2_miss",
                    "ls_l1_d_tlb_miss.tlb_reload_coalesced_page_miss")


def cpu_jiffies(cpu):
    with open("/proc/stat") as fh:
        for line in fh:
            if line.startswith("cpu%d " % cpu):
                v = [int(x) for x in line.split()[1:]]
                total = sum(v)
                idle = v[3] + (v[4] if len(v) > 4 else 0)
                return total, idle
    return 0, 0


def parse_stat(text):
    """perf stat -x, CSV -> {event: (value, enabled_pct)}; value may be None."""
    out = {}
    for line in text.splitlines():
        if line.startswith("#") or "," not in line:
            continue
        f = line.split(",")
        if len(f) < 3:
            continue
        ev = f[2]
        try:
            val = float(f[0])
        except ValueError:
            val = None  # "<not counted>", "<not supported>", "nan"
        try:
            en = float(f[4]) if len(f) > 4 and f[4] else None
        except ValueError:
            en = None
        out[ev] = (val, en)
    return out


def run_pair(file, index, k, iters, queries, seed, n_arg, group, tmpdir):
    events = {**GROUPS, **GROUPS_NARROW, **GROUPS_CLOSE}[group]
    pout = os.path.join(tmpdir, "stat.csv")
    jin = os.path.join(tmpdir, "inner.json")
    jout = os.path.join(tmpdir, "receipt.json")
    inner = [BIN, "--perf-inner", "--files", file, "--n", str(n_arg),
             "--kernels", index, "--k", str(k), "--queries", str(queries),
             "--seed", str(seed), "--perf-iters", str(iters),
             "--perf-json-out", jin, "--out", jout]
    cmd = ["perf", "stat", "-x,", "-o", pout, "-e",
           "{" + ",".join(events) + "}", "--"] + inner
    p = subprocess.run(cmd, capture_output=True, text=True)
    stat = parse_stat(open(pout).read()) if os.path.exists(pout) else {}
    inrec = {}
    if os.path.exists(jin):
        inrec = json.load(open(jin))
        os.remove(jin)
    if os.path.exists(pout):
        os.remove(pout)
    ok = p.returncode == 0 and bool(inrec)
    return dict(stat=stat, inner=inrec, ok=ok, rc=p.returncode,
                stderr=p.stderr[-400:] if not ok else "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", required=True)
    ap.add_argument("--n", type=int, required=True, help="0 means full file")
    ap.add_argument("--label", required=True, help="human n label, e.g. 50M or full")
    ap.add_argument("--indexes", nargs="+", default=["binary.serial", "eytz.serial"])
    ap.add_argument("--ks", nargs="+", type=int, default=[1, 8, 32])
    ap.add_argument("--groups", nargs="+", default=["core", "walk", "fill"])
    ap.add_argument("--queries", type=int, default=20000)
    ap.add_argument("--iters", type=int, default=150)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--out", required=True)
    ap.add_argument("--arm", default="thp_always")
    args = ap.parse_args()

    tmpdir = TMP_BASE
    os.makedirs(tmpdir, exist_ok=True)
    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)

    tj0, ij0 = cpu_jiffies(3)   # cpu3 is cpu2's SMT sibling (thread_siblings=2-3)
    tj1 = ij1 = 0

    records = []
    checked_tot = 0
    mism_tot = 0
    pairs = {}
    for group in args.groups:
        for k in args.ks:
            for rep in range(args.reps):
                order = args.indexes if rep % 2 == 0 else list(reversed(args.indexes))
                for ix in order:
                    base = run_pair(args.file, ix, k, 0, args.queries, args.seed,
                                    args.n, group, tmpdir)
                    meas = run_pair(args.file, ix, k, args.iters, args.queries,
                                    args.seed, args.n, group, tmpdir)
                    if not (base["ok"] and meas["ok"]):
                        print("FAIL pair %s %s k=%d %s" % (ix, group, k,
                              base["stderr"] or meas["stderr"]), flush=True)
                        continue
                    checked_tot += meas["inner"].get("checked") or 0
                    mism_tot += meas["inner"].get("mismatches") or 0
                    rec = dict(group=group, index=ix, k=k, rep=rep)
                    for ev in {**GROUPS, **GROUPS_NARROW, **GROUPS_CLOSE}[group]:
                        b = base["stat"].get(ev, (None, None))[0]
                        m = meas["stat"].get(ev, (None, None))[0]
                        ben = meas["stat"].get(ev, (None, None))[1]
                        if b is None or m is None or args.iters <= 0:
                            rec[ev] = None
                        else:
                            rec[ev] = (m - b) / float(args.iters)
                        rec[ev + "@en%"] = ben
                    rec["base_count"] = meas["inner"].get("count")
                    records.append(rec)
                    pairs[(group, ix, k)] = pairs.get((group, ix, k), [])
                    pairs[(group, ix, k)].append(rec)
                    print("pair %-4s %-14s k=%-2d rep=%d tlbmiss=%s walk4k=%s "
                          "instr=%s brn=%s" % (
                              group, ix, k, rep,
                              _fmt(rec.get("ls_l1_d_tlb_miss.all")),
                              _fmt(rec.get("ls_l1_d_tlb_miss.tlb_reload_4k_l2_miss")),
                              _fmt(rec.get("instructions")),
                              _fmt(rec.get("ex_ret_brn_misp"))), flush=True)

    tj1, ij1 = cpu_jiffies(3)

    # probes per query for each (index,k): deterministic, taken from the sweep
    # probe count so the per-probe figure in the worked example is measured.
    probes = {}
    for ix in args.indexes:
        for k in args.ks:
            probes[(ix, k)] = measure_probes(args.file, ix, k, args.n,
                                             args.queries, args.seed)

    summary = build_summary(args, pairs, probes, records)
    sib_total = tj1 - tj0
    sib_busy = (tj1 - tj0) - (ij1 - ij0)
    summary["metadata"] = dict(
        dataset=os.path.basename(args.file), n_arg=args.n, n_label=args.label,
        arm=args.arm, queries=args.queries, iters=args.iters, reps=args.reps,
        seed=args.seed, groups={**GROUPS, **GROUPS_NARROW, **GROUPS_CLOSE}, oracle_checked_total=checked_tot,
        oracle_mismatches_total=mism_tot,
        smt_sibling_cpu=3, smt_sibling_busy_pct=(
            round(100.0 * sib_busy / sib_total, 2) if sib_total else None),
        thp_enabled=open("/sys/kernel/mm/transparent_hugepage/enabled").read().strip(),
        glibc_tunables=os.environ.get("GLIBC_TUNABLES", ""),
        loadavg=open("/proc/loadavg").read().strip(),
        governor=open("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor").read().strip()
        if os.path.exists("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor") else "",
    )
    with open(args.out, "w") as fh:
        json.dump(summary, fh, indent=1)
    print("oracle checked %d mismatches %d" % (checked_tot, mism_tot))
    print("wrote %s" % args.out)
    return 0 if mism_tot == 0 else 4


def _fmt(v):
    return "   na" if v is None else "%7.1f" % v


FAMILY = {"binary": "binary", "eytz": "eytzinger", "pgm": "pgm", "rmi": "rmi"}


def measure_probes(file, index, k, n_arg, queries, seed):
    """probes per query, from a one-rep sweep (probe count is deterministic).

    The sweep receipt identifies a row by family/engine, not by CLI kernel id,
    so the match is on family plus k.
    """
    tmp = os.path.join(TMP_BASE, "probe_sweep_%s_%d.json" % (
        index.replace(".", "_"), k))
    cmd = [BIN, "--files", file, "--n", str(n_arg), "--kernels", index,
           "--k", str(k), "--queries", str(queries), "--seed", str(seed),
           "--reps", "1", "--warmup", "0", "--kinds", "existing",
           "--out", tmp]
    subprocess.run(cmd, capture_output=True, text=True)
    if not os.path.exists(tmp):
        return None
    d = json.load(open(tmp))
    fam = FAMILY.get(index.split(".")[0], index.split(".")[0])
    for r in d.get("records", []):
        if r.get("family") == fam and r.get("k") == k and r.get("kind") == "existing":
            c = r.get("count") or 0
            return dict(probes_total=r.get("probes"), count=c,
                        probes_per_query=(r.get("probes") / c) if c else None)
    return None


def build_summary(args, pairs, probes, records):
    """Median per-rep delta per (group,index,k,event), then both denominators."""
    out = {"schema": "epsdelta.frontier.cause.perf/1", "cells": []}
    q = args.queries
    for group in args.groups:
        for ix in args.indexes:
            for k in args.ks:
                recs = pairs.get((group, ix, k), [])
                if not recs:
                    continue
                cell = dict(group=group, index=ix, k=k, queries=q, iters=args.iters,
                            reps=len(recs), events={})
                pr = probes.get((ix, k)) or {}
                for ev in {**GROUPS, **GROUPS_NARROW, **GROUPS_CLOSE}[group]:
                    vals = [r[ev] for r in recs if r.get(ev) is not None]
                    if not vals:
                        cell["events"][ev] = dict(per_iter=None, per_query_A=None,
                                                  per_query_B=None, status="unavailable")
                        continue
                    pi = statistics.median(vals)
                    cell["events"][ev] = dict(
                        per_iter=pi,
                        per_query_A=pi / q,
                        per_query_B=pi / (q * args.iters),
                        n_reps=len(vals),
                        iqr_rel=_iqr(vals),
                        enabled_pct=[r.get(ev + "@en%") for r in recs],
                    )
                # true page walks = sum of whichever reload-from-walker misses
                # this group carries (all three in the trio, 4k+2m in narrow)
                wev = [e for e in PAGE_WALK_EVENTS
                       if e in {**GROUPS, **GROUPS_NARROW, **GROUPS_CLOSE}[group]]
                pw = [r for r in recs if wev and all(r.get(e) is not None for e in wev)]
                if pw:
                    walk_pi = statistics.median([sum(r[e] for e in wev) for r in pw])
                    cell["events"]["page_walks_total"] = dict(
                        per_iter=walk_pi, per_query_A=walk_pi / q,
                        per_query_B=walk_pi / (q * args.iters), n_reps=len(pw))
                cell["probes"] = pr
                out["cells"].append(cell)
    return out


def _iqr(vals):
    if len(vals) < 2:
        return 0.0
    s = sorted(vals)
    med = statistics.median(s)
    q1 = statistics.median(s[: len(s) // 2])
    q3 = statistics.median(s[(len(s) + 1) // 2:])
    return ((q3 - q1) / med) if med else 0.0


if __name__ == "__main__":
    sys.exit(main())
