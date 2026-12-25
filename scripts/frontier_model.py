#!/usr/bin/env python3
"""Concurrency sweep: the MLP concurrency curve k* and a
closed-form predictive latency model T(k).

Every number this script reports is reproducible from the receipts in
artifacts/proofs/frontier/trackA/ plus the userspace memory probe. The
subcommands are:

  control     instructions per query at k = 1, 8, 32 (the Step 0 gate)
  sweep       per-cell table from the main sweep receipts
  counters    run perf stat with five named events around --perf-inner
  features    join timing and counters into features.csv
  fit         fit both response forms, leave-dataset-out validation
  crossover   k* for every index pair, bootstrap CI over repetitions
  synthetic   write the held-out synthetic distributions
  plot        one PDF per dataset with T(k), TP(k) and the model

No dependency beyond numpy; matplotlib is used only by `plot`.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import os
import statistics
import subprocess
import sys

import numpy as np

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ART = os.path.join(REPO, "artifacts", "proofs", "frontier", "trackA")
RES = os.path.join(REPO, "results", "frontier", "trackA")
DATA = os.environ.get("EPSDELTA_DATA_DIR", os.path.join(REPO, "data", "sosd"))
SYNTH = os.path.join(DATA, "synthetic")
BIN = os.path.join(REPO, "build", "epsdelta_frontier")
WRAP = os.path.join(REPO, "scripts", "frontier_run.sh")

DATASETS = ["books", "fb", "osm_cellids", "wiki_ts"]
STEPPERS = ["binary", "eytzinger", "pgm", "rmi"]
LEARNED = ["pgm", "rmi"]
KS = [1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64]
PERF_EVENTS = [
    "cycles:u",
    "instructions",
    "l2_cache_misses_from_dc_misses",
    "ls_dispatch.ld_dispatch",
    "ls_dmnd_fills_from_sys.mem_io_local",
]


# --------------------------------------------------------------------------
# receipt handling
# --------------------------------------------------------------------------
def read_json(path):
    with open(path) as fh:
        return json.load(fh)


def sweep_path(ds, n=50000000):
    tag = f"{n // 1000000}m" if n else "full"
    return os.path.join(ART, f"sweep_{ds}_n{tag}.json")


def load_sweep(ds, n=50000000):
    return read_json(sweep_path(ds, n))


def cells(receipt, kind="existing", shapes=("batch", "serialized", "pipelined")):
    """summary rows as dicts keyed by (index, shape, k)."""
    out = {}
    for s in receipt["summary"]:
        if s["kind"] != kind or s["shape"] not in shapes:
            continue
        out[(s["index"], s["shape"], s["k"])] = s
    return out


def reps_of(receipt, index, shape, k, kind="existing"):
    return [r for r in receipt["records"]
            if r["index"] == index and r["shape"] == shape
            and r["k"] == k and r["kind"] == kind]


def null_floor(receipt):
    m = receipt["metadata"]["null_overhead_ns"]["kway"]
    return {int(k): v for k, v in m.items()}


def meta(receipt):
    return receipt["metadata"]


# --------------------------------------------------------------------------
# control: the Step 0 gate
# --------------------------------------------------------------------------
def cmd_control(args):
    rows = []
    for name in args.receipts:
        d = read_json(name)
        q = d["metadata"]["queries"]
        rows.append((d, q))
    table = []
    for d, q in rows:
        for r in d["records"]:
            c = r["counters_per_iter"]
            i = r["inner"]
            probes = i["probes"] / float(i["count"]) if i["count"] else 0.0
            table.append(dict(
                index=r["index"], shape=r["shape"], k=r["k"], group=r["group"],
                instr_per_q=c.get("instructions", 0.0) / q,
                cyc_per_q=c.get("cycles:u", 0.0) / q,
                l2miss_per_q=c.get("l2_cache_misses_from_dc_misses", 0.0) / q,
                mab_per_q=c.get("ls_mab_alloc.all_allocations", 0.0) / q,
                lddisp_per_q=c.get("ls_dispatch.ld_dispatch", 0.0) / q,
                l1dtlb_per_q=c.get("ls_l1_d_tlb_miss.all", 0.0) / q,
                mean_ns=i["mean_ns"], probes_per_q=probes,
                instr_per_probe=(c.get("instructions", 0.0) / q / probes) if probes else 0.0,
            ))
    core = [t for t in table if t["group"] == "core"]
    hdr = ("index shape k instr_per_q cyc_per_q l2miss_per_q mab_per_q "
           "mean_ns probes_per_q instr_per_probe")
    print(hdr)
    for t in sorted(core, key=lambda t: (t["index"], t["shape"], t["k"])):
        print(f"{t['index']:10s} {t['shape']:11s} {t['k']:3d} "
              f"{t['instr_per_q']:9.1f} {t['cyc_per_q']:9.1f} {t['l2miss_per_q']:9.2f} "
              f"{t['mab_per_q']:8.2f} {t['mean_ns']:9.1f} {t['probes_per_q']:9.2f} "
              f"{t['instr_per_probe']:11.1f}")
    print()
    print("flatness of instructions per query across k (serialized rows)")
    for ix in sorted({t["index"] for t in core}):
        vals = {t["k"]: t["instr_per_q"] for t in core
                if t["index"] == ix and t["shape"] == "serialized"}
        if len(vals) < 2:
            continue
        hi, lo = max(vals.values()), min(vals.values())
        big = max(vals)
        small = [v for k, v in vals.items() if k >= 8]
        spread_all = (hi - lo) / (0.5 * (hi + lo)) * 100.0
        spread_hi = ((max(small) - min(small)) / statistics.mean(small) * 100.0) if small else 0.0
        print(f"  {ix:10s} " + " ".join(f"k={k}:{v:7.1f}" for k, v in sorted(vals.items()))
              + f"   spread all k {spread_all:5.1f}%  spread k>=8 {spread_hi:4.1f}%"
              + f"  max at k={big}")
    os.makedirs(RES, exist_ok=True)
    out = os.path.join(RES, "control_table.csv")
    with open(out, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(table[0].keys()))
        w.writeheader()
        w.writerows(table)
    print(f"\nwrote {out}")


# --------------------------------------------------------------------------
# sweep summary
# --------------------------------------------------------------------------
def cmd_sweep(args):
    for ds in args.datasets:
        r = load_sweep(ds, args.n)
        m = meta(r)
        print(f"\n=== {ds} n={m['n']} valid={m['valid']} iqr_max={m.get('iqr_max_rel', 'n/a')}"
              f" loadavg {m['loadavg_1m_effective_before']} / {m['loadavg_1m_effective_after']}"
              f" oracle {m['oracle_checked']} checked, {m['oracle_mismatches']} mismatches")
        c = cells(r)
        for ix in STEPPERS + ["tlx"]:
            for sh in ("batch", "serialized", "pipelined"):
                row = [(k, c[(ix, sh, k)]) for k in KS if (ix, sh, k) in c]
                if not row:
                    continue
                tp1 = None
                line = []
                for k, s in row:
                    tp = s["throughput_q_per_ns_median"]
                    if k == 1:
                        tp1 = tp
                    gain = tp / tp1 if tp1 else float("nan")
                    flag = "*" if s["noisy"] else ""
                    line.append(f"{k}:{gain:.2f}{flag}")
                print(f"  {ix:10s} {sh:11s} tp1={tp1:.5f}  gains " + " ".join(line))


# --------------------------------------------------------------------------
# counters: five named events around the inner harness
# --------------------------------------------------------------------------
def run_perf_inner(ds_file, index, k, shape, kind, iters, n, seed=42, queries=20000,
                   events=None):
    inner = [BIN, "--perf-inner", "--quiet", "--files", ds_file,
             "--n", str(n), "--indexes", index, "--k", str(k),
             "--queries", str(queries), "--reps", "1", "--warmup", "1",
             "--shapes", shape, "--kinds", kind, "--seed", str(seed),
             "--perf-iters", str(iters)]
    ev = events or PERF_EVENTS
    cmd = ["perf", "stat", "-x,", "-e", ",".join(ev), "--"] + inner
    out = subprocess.run(cmd, capture_output=True, text=True)
    vals = {}
    # perf stat writes its report to stderr; accept both streams.
    for line in (out.stdout + "\n" + out.stderr).splitlines():
        parts = line.split(",")
        if len(parts) >= 3 and parts[2] in ev:
            try:
                vals[parts[2]] = float(parts[0])
            except ValueError:
                vals[parts[2]] = float("nan")
    if not vals:
        vals["error"] = out.stderr[-400:]
        raise SystemExit("perf produced no counters:\n" + out.stderr[-400:])
    return vals


def cmd_counters(args):
    """Measure counters for the feature table. Wraps perf in the crew window."""
    os.makedirs(ART, exist_ok=True)
    plan = []
    for ds in args.datasets:
        for ix in args.indexes:
            for k in args.ks:
                plan.append((ds, ix, k))
    recs = []
    for ds, ix, k in plan:
        f = args.template.format(dir=args.dir, ds=ds)
        row = {"dataset": ds, "index": ix, "k": k, "iters": args.iters,
               "n": args.n, "queries": 20000, "pairs": []}
        ev = args.events
        run_perf_inner(f, ix, k, "serialized", "existing", 0, args.n, events=ev)  # throwaway
        for _ in range(args.reps):
            base = run_perf_inner(f, ix, k, "serialized", "existing", 0, args.n, events=ev)
            meas = run_perf_inner(f, ix, k, "serialized", "existing", args.iters, args.n,
                                  events=ev)
            d = {e: (meas.get(e, float("nan")) - base.get(e, float("nan"))) / args.iters
                 for e in ev}
            row["pairs"].append(d)
        med = {e: statistics.median([p[e] for p in row["pairs"]]) for e in ev}
        row["per_iter"] = med
        row["per_query"] = {e: v / 20000 for e, v in med.items()}
        recs.append(row)
        q = row["per_query"]
        print(f"{ds:12s} {ix:10s} k={k:<3d} " + " ".join(
            f"{e.split('.')[-1].split(':')[0]}={q[e]:8.2f}" for e in ev), flush=True)
    out = os.path.join(ART, args.out)
    with open(out, "w") as fh:
        json.dump({"schema": "epsdelta.frontier.trackA.counters/1",
                   "events": args.events, "records": recs}, fh, indent=1)
    print(f"wrote {out}")


# --------------------------------------------------------------------------
# features
# --------------------------------------------------------------------------
def memory_probe_latencies():
    p = os.path.join(REPO, "artifacts", "proofs", "frontier", "memory_probe.json")
    d = read_json(p)
    lat = {}
    for row in d.get("dependent", d.get("pointer_chase", [])):
        key = row.get("size_label") or row.get("size")
        lat[str(key)] = row.get("ns_per_access", row.get("ns"))
    return d, lat


def cmd_features(args):
    """Structural inputs per (index, dataset): d, miss probability, L0, c."""
    ctr = read_json(os.path.join(ART, args.counters))
    per_q = {}
    for r in ctr["records"]:
        per_q[(r["dataset"], r["index"], r["k"])] = r["per_query"]
    rows = []
    for ds in args.datasets:
        r = load_sweep(ds, args.n)
        c = cells(r)
        floor = null_floor(r)
        for ix in STEPPERS:
            k1 = "1"
            cnt = per_q.get((ds, ix, 1))
            if cnt is None:
                continue
            ld = cnt["ls_dispatch.ld_dispatch"]
            l2m = cnt["l2_cache_misses_from_dc_misses"]
            dram = cnt["ls_dmnd_fills_from_sys.mem_io_local"]
            # probes per query: the stepper advances once per dependent probe
            reps = reps_of(r, ix, "serialized", 1)
            d = statistics.median([x["probes"] / x["count"] for x in reps])
            t1 = c[(ix, "serialized", 1)]["mean_ns_median"]
            rows.append(dict(
                dataset=ds, index=ix, n=meta(r)["n"],
                d_probes=d, ld_per_q=ld,
                l2_miss_per_q=l2m, dram_fill_per_q=dram,
                l2_miss_prob=(l2m / ld) if ld else float("nan"),
                dram_share=(dram / l2m) if l2m else float("nan"),
                instr_per_q=cnt["instructions"], cyc_per_q=cnt["cycles:u"],
                ns_per_q_serialized_k1=t1,
                ns_per_q_batch=c[(ix, "batch", 1)]["mean_ns_median"],
                floor_k1=floor.get(1, 0.0),
            ))
    out = os.path.join(RES, args.out)
    os.makedirs(RES, exist_ok=True)
    with open(out, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    for r in rows:
        print(f"{r['dataset']:12s} {r['index']:10s} d={r['d_probes']:6.2f} "
              f"l2miss={r['l2_miss_prob']:6.3f} dramshare={r['dram_share']:6.3f} "
              f"T1={r['ns_per_q_serialized_k1']:8.1f} Tb={r['ns_per_q_batch']:8.1f} "
              f"cyc/q={r['cyc_per_q']:8.1f}")
    print(f"\nwrote {out}")


# --------------------------------------------------------------------------
# fitting helpers
# --------------------------------------------------------------------------
def nelder_mead(f, x0, steps, iters=4000, tol=1e-12):
    x0 = np.asarray(x0, dtype=float)
    n = len(x0)
    simplex = [x0] + [x0 + np.eye(n)[i] * steps[i] for i in range(n)]
    vals = [f(p) for p in simplex]
    for _ in range(iters):
        order = np.argsort(vals)
        simplex = [simplex[i] for i in order]
        vals = [vals[i] for i in order]
        if abs(vals[-1] - vals[0]) < tol:
            break
        centroid = np.mean(simplex[:-1], axis=0)
        xr = centroid + (centroid - simplex[-1])
        fr = f(xr)
        if fr < vals[0]:
            xe = centroid + 2.0 * (centroid - simplex[-1])
            fe = f(xe)
            simplex[-1], vals[-1] = (xe, fe) if fe < fr else (xr, fr)
        elif fr < vals[-2]:
            simplex[-1], vals[-1] = xr, fr
        else:
            xc = centroid + 0.5 * (simplex[-1] - centroid)
            fc = f(xc)
            if fc < vals[-1]:
                simplex[-1], vals[-1] = xc, fc
            else:
                for i in range(1, n + 1):
                    simplex[i] = simplex[0] + 0.5 * (simplex[i] - simplex[0])
                    vals[i] = f(simplex[i])
    best = int(np.argmin(vals))
    return simplex[best], vals[best]


def form_a(k, a, ksat, p):
    return 1.0 + a * np.power(np.asarray(k, float) / ksat, p)


def form_b(k, b, ksat):
    return 1.0 + b * np.maximum(0.0, np.asarray(k, float) / ksat - 1.0)


def fit_form(cell_rows, form, init, steps, use_floor=True):
    """cell_rows: list of dicts with d, l0, c, k, t_meas."""
    k = np.array([r["k"] for r in cell_rows], float)
    d = np.array([r["d"] for r in cell_rows], float)
    l0 = np.array([r["l0"] for r in cell_rows], float)
    c = np.array([r["c"] for r in cell_rows], float)
    fl = np.array([r["floor"] if use_floor else 0.0 for r in cell_rows], float)
    t = np.array([r["t"] for r in cell_rows], float)

    def loss(theta):
        g = form(k, *theta)
        pred = fl + d * l0 * g + c
        if np.any(pred <= 0):
            return 1e9
        res = np.log(pred) - np.log(t)
        return float(np.mean(res * res))

    theta, val = nelder_mead(loss, init, steps)
    g = form(k, *theta)
    pred = fl + d * l0 * g + c
    rel = pred / t - 1.0
    return dict(theta=[float(x) for x in theta], loss=val,
                rel_err=float(np.mean(np.abs(rel))),
                rmse_log=float(math.sqrt(val)),
                n=int(len(t)))


def bootstrap_ci(vals, n_boot=4000, seed=7):
    rng = np.random.default_rng(seed)
    vals = np.asarray(vals, float)
    if len(vals) < 2:
        return float("nan"), float("nan")
    idx = rng.integers(0, len(vals), size=(n_boot, len(vals)))
    boot = np.median(vals[idx], axis=1)
    return float(np.percentile(boot, 2.5)), float(np.percentile(boot, 97.5))




# --------------------------------------------------------------------------
# synthetic held-out distributions (falsification set)
# --------------------------------------------------------------------------
def gen_keys(kind, n, seed):
    """Sorted unique uint64 keys from a documented generator."""
    rng = np.random.default_rng(seed)
    U = rng.random(n)
    if kind == "pareto":
        # Pareto type I on (1, inf) with shape 1.2, the heavy tail case.
        x = (1.0 - U) ** (-1.0 / 1.2)
        x = x - 1.0
    elif kind == "lognormal":
        x = np.exp(rng.normal(0.0, 1.5, n))
        x = x - x.min()
    elif kind == "piecewise":
        # 80 percent of the mass in the first 10 percent of the value range,
        # 20 percent spread over the rest: a CDF with one sharp kink.
        cut = rng.random(n) < 0.8
        lo = rng.random(n) * 0.1
        hi = 0.1 + rng.random(n) * 0.9
        x = np.where(cut, lo, hi)
    elif kind == "noisystep":
        # 1000 equal-mass steps plus uniform noise inside each step.
        step = rng.integers(0, 1000, n).astype(np.float64)
        x = step / 1000.0 + rng.random(n) / 1000.0
    else:
        raise SystemExit("unknown synthetic kind: " + kind)
    x = (x - x.min()) / (x.max() - x.min())
    keys = np.floor(x * (2.0 ** 63)).astype(np.uint64)
    keys = np.unique(keys)
    return keys


def cmd_synth(args):
    os.makedirs(SYNTH, exist_ok=True)
    manifest = []
    for kind in args.kinds:
        keys = gen_keys(kind, args.n, args.seed)
        path = os.path.join(SYNTH, f"{kind}_{args.n // 1000000}M_uint64.bin")
        with open(path, "wb") as fh:
            np.array([len(keys)], dtype=np.uint64).tofile(fh)
            keys.tofile(fh)
        manifest.append(dict(kind=kind, path=path, n=int(len(keys)), seed=args.seed))
        print(f"{kind:10s} n={len(keys)} -> {path}")
    with open(os.path.join(ART, "synthetic_manifest.json"), "w") as fh:
        json.dump({"generator": "scripts/frontier_model.py cmd_synth",
                   "seed": args.seed, "files": manifest}, fh, indent=1)


# --------------------------------------------------------------------------
# structural model
# --------------------------------------------------------------------------
GHZ = 3.07  # measured TSC / core clock during the windows (see the freq trace)


def measured_latencies():
    """Footprint probe latencies in ns, from the userspace pointer chase."""
    d = read_json(os.path.join(REPO, "artifacts", "proofs", "frontier", "memory_probe.json"))
    want = {}
    for r in d.get("pointer_chase", []):
        ws = int(r["working_set_bytes"])
        ns = float(r["ns_per_dependent_access"])
        tag = ("L1" if ws <= 16384 else "L2" if ws <= 262144
               else "L3" if ws <= 4194304 else "DRAM")
        want.setdefault(tag, ns)
    return want, d


def load_counters(primary, tlb_file=None):
    """Merge counter records keyed by (dataset, index, k)."""
    out = {}
    for fn in (primary, tlb_file):
        if not fn or not os.path.exists(os.path.join(ART, fn)):
            continue
        for r in read_json(os.path.join(ART, fn))["records"]:
            key = (r["dataset"], r["index"], r["k"])
            out.setdefault(key, {}).update(r["per_query"])
    return out


def load_small(files):
    vals = {}
    for fn in files:
        path = os.path.join(ART, fn)
        if not os.path.exists(path):
            continue
        d = read_json(path)
        n = meta(d)["n"]
        for s in d["summary"]:
            if s["kind"] == "existing":
                vals[(s["index"], s["shape"], n)] = s["mean_ns_median"]
        for r in d["records"]:
            if r["kind"] == "existing" and r["shape"] == "serialized":
                vals[("d", r["index"], n)] = r["probes"] / r["count"]
    return vals


def build_cells(datasets, counters, small, n=50000000, shape="serialized", kind="existing"):
    lat, _ = measured_latencies()
    out = []
    for ds in datasets:
        rec = load_sweep(ds, n)
        c = cells(rec, kind=kind)
        floor = null_floor(rec)
        for ix in STEPPERS:
            if not all((ix, shape, k) in c for k in KS):
                continue
            cnt = counters.get((ds, ix, 1))
            if cnt is None:
                continue
            t = {k: c[(ix, shape, k)]["mean_ns_median"] for k in KS}
            tp = {k: c[(ix, shape, k)]["throughput_q_per_ns_median"] for k in KS}
            rr = reps_of(rec, ix, "serialized", 1, kind)
            dprobes = statistics.median([x["probes"] / x["count"] for x in rr])
            dram = cnt.get("ls_dmnd_fills_from_sys.mem_io_local", 0.0)
            walk = cnt.get("ls_l1_d_tlb_miss.all", 0.0)
            out.append(dict(
                dataset=ds, index=ix, n=meta(rec)["n"], shape=shape, kind=kind,
                d=dprobes, t=t, tp=tp, floor=floor, lat=lat,
                dram=dram, walk=walk, ipq=cnt.get("instructions", float("nan")),
                cycq=cnt.get("cycles:u", float("nan")),
                t_serial1=t[1], floor1=floor.get(1, 0.0),
                c2000=small.get((ix, "serialized", 2000), float("nan")),
                c5000=small.get((ix, "serialized", 5000), float("nan")),
                d5000=small.get(("d", ix, 5000), float("nan")),
            ))
    return out


SERVICE_NORM = 2.0  # quadrature blend of the compute and memory service terms


def service(row, cpi, ltxn, wmult=1.5):
    """Predicted saturated service time per query in ns, from structure."""
    x = row["dram"] + wmult * row["walk"]
    mem = x * ltxn
    cpu = row["ipq"] * cpi / GHZ
    if SERVICE_NORM > 0.0:
        q = SERVICE_NORM
        s = (mem ** q + cpu ** q) ** (1.0 / q)
    else:
        s = max(mem, cpu)
    return s, mem, cpu


def roof_at(row, cpi, ltxn, k, q=2.0, wmult=1.5):
    s, _, _ = service(row, cpi, ltxn, wmult)
    return row["floor"].get(int(k), 0.0) + (row["t_serial1"] ** q + (k * s) ** q) ** (1.0 / q)


def roof(row, cpi, ltxn, wmult=1.5, use_floor=True, q=2.0):
    """Closed form: T(k) = floor(k) + ||(T_lat, k*S)||_q, the smoothed roofline.

    q = 1 is the pure sum (latency plus queueing), q -> inf recovers the hard
    roofline max(T_lat, k*S). q is one global constant fitted once.
    """
    s, _, _ = service(row, cpi, ltxn, wmult)
    out = {}
    for k in KS:
        f = row["floor"].get(k, 0.0) if use_floor else 0.0
        tl = row["t_serial1"]
        out[k] = f + (tl ** q + (k * s) ** q) ** (1.0 / q)
    return out


def simple_form(row, theta, which="a"):
    """Pre-registered forms: T(k) = d*L0*g(k) + c, L0 measured per cell."""
    if which == "a":
        a, ksat, p = theta
        g = lambda k: 1.0 + a * (k / ksat) ** p
    else:
        b, ksat = theta
        g = lambda k: 1.0 + b * max(0.0, k / ksat - 1.0)
    cval = row["c_est"]
    l0 = (row["t_serial1"] - row["floor1"] - cval) / row["d"]
    return {k: row["floor"].get(k, 0.0) + row["d"] * l0 * g(k) + cval for k in KS}


def rel_errors(pred, meas):
    return np.array([pred[k] / meas[k] - 1.0 for k in KS])


def fit_roof(rows, q=2.0, fit_q=False):
    """Fit the global constants (CPI, L_txn, and optionally q) on T(k)."""
    def loss(th):
        cpi, ltxn = th[0], th[1]
        qq = th[2] if len(th) > 2 else q
        if cpi <= 0.05 or ltxn <= 0.5 or qq < 1.0:
            return 1e9
        tot = 0.0
        for r in rows:
            p = roof(r, cpi, ltxn, q=qq)
            for k in KS:
                tot += math.log(p[k] / r["t"][k]) ** 2
        return tot / (len(rows) * len(KS))

    x0 = (0.75, 8.0) if not fit_q else (0.75, 8.0, 2.0)
    steps = (0.2, 2.0) if not fit_q else (0.2, 2.0, 0.7)
    th, val = nelder_mead(loss, x0, steps)
    th = [float(x) for x in th]
    return (th + [q])[:3], float(val)


def fit_simple(rows, which="a"):
    ks = np.array([r["t"][k] for r in rows for k in KS], float)
    if which == "a":
        def loss(th):
            if th[1] <= 0.5 or th[2] <= 0:
                return 1e9
            res = []
            for r in rows:
                p = simple_form(r, th, "a")
                res.extend([math.log(p[k] / r["t"][k]) for k in KS])
            return float(np.mean(np.square(res)))

        th, val = nelder_mead(loss, (1.0, 20.0, 1.0), (0.5, 8.0, 0.5))
    else:
        def loss(th):
            if th[1] <= 0.5 or th[0] < 0:
                return 1e9
            res = []
            for r in rows:
                p = simple_form(r, th, "b")
                res.extend([math.log(p[k] / r["t"][k]) for k in KS])
            return float(np.mean(np.square(res)))

        th, val = nelder_mead(loss, (1.0, 20.0), (0.5, 8.0))
    return [float(x) for x in th], float(val)


def ranking_report(rows, predictor, label, out_lines):
    """Top-1 winner and pairwise accuracy against the k=1 ranking heuristic."""
    by = {}
    for r in rows:
        by.setdefault(r["dataset"], []).append(r)
    top_hit = top_tot = 0
    pair_hit = pair_tot = 0
    base_hit = 0
    misses = []
    for ds, rs in by.items():
        for k in KS:
            meas = {r["index"]: r["tp"][k] for r in rs}
            pred = {r["index"]: k / predictor(r)[k] for r in rs}
            mw = max(meas, key=meas.get)
            pw = max(pred, key=pred.get)
            top_hit += int(pw == mw)
            top_tot += 1
            idx = [r["index"] for r in rs]
            for i in range(len(idx)):
                for j in range(i + 1, len(idx)):
                    a, b = idx[i], idx[j]
                    truth = meas[a] > meas[b]
                    guess = pred[a] > pred[b]
                    trivial = meas[a] > meas[b] if k == KS[0] else None
                    t1 = meas[a] > meas[b]
                    k1 = rs[0]  # unused
                    pair_hit += int(guess == truth)
                    pair_tot += 1
                    if not guess == truth:
                        misses.append((ds, k, a, b, round(meas[a] / meas[b], 3),
                                       round(pred[a] / pred[b], 3)))
    acc = 100.0 * pair_hit / pair_tot
    out_lines.append(f"  {label}: top1 {top_hit}/{top_tot} = {100.0 * top_hit / top_tot:5.1f}%"
                     f"   pairwise {pair_hit}/{pair_tot} = {acc:5.1f}%")
    return acc, misses


def pair_accuracy(rows, predictor):
    """Pairwise ordering accuracy per index pair, model and trivial."""
    pairs = {}
    by = {}
    for r in rows:
        by.setdefault(r["dataset"], []).append(r)
    for ds, rs in by.items():
        names = [r["index"] for r in rs]
        for i in range(len(names)):
            for j in range(i + 1, len(names)):
                a, b = names[i], names[j]
                ra = next(r for r in rs if r["index"] == a)
                rb = next(r for r in rs if r["index"] == b)
                pick_a = ra["tp"][KS[0]] > rb["tp"][KS[0]]
                cell = pairs.setdefault((a, b), [0, 0, 0, 0])
                for k in KS:
                    truth = ra["tp"][k] > rb["tp"][k]
                    pa = predictor(ra)[k]   # latency, so smaller is faster
                    pb = predictor(rb)[k]
                    cell[0] += int((pa < pb) == truth)
                    cell[1] += 1
                    cell[2] += int(pick_a == truth)
                    cell[3] += 1
    return pairs


def winner_on_changing_cells(rows, predictor, pair=("binary", "eytzinger")):
    """Non-degenerate winner task: only the cells where the winner changes."""
    by = {}
    for r in rows:
        by.setdefault(r["dataset"], []).append(r)
    hit = tot = base = 0
    for ds, rs in by.items():
        ra = next(r for r in rs if r["index"] == pair[0])
        rb = next(r for r in rs if r["index"] == pair[1])
        pick_a = ra["tp"][KS[0]] > rb["tp"][KS[0]]
        for k in KS:
            if k == KS[0]:
                continue
            truth = ra["tp"][k] > rb["tp"][k]
            pa = predictor(ra)[k]   # latency, so smaller is faster
            pb = predictor(rb)[k]
            hit += int((pa < pb) == truth)
            base += int(pick_a == truth)
            tot += 1
    return hit, tot, base


def predicted_kstar(pred_a, pred_b, hi=200.0):
    """First k where the predicted throughput order flips, interpolated."""
    sign0 = None
    prev = None
    kk = 1.0
    while kk <= hi:
        ta = pred_a(kk)
        tb = pred_b(kk)
        d = tb - ta
        if sign0 is None:
            sign0 = d
        elif (d > 0) != (sign0 > 0):
            if prev is None:
                return kk
            lo, hi_k = prev, kk
            for _ in range(40):
                mid = 0.5 * (lo + hi_k)
                dm = pred_b(mid) - pred_a(mid)
                if (dm > 0) == (sign0 > 0):
                    lo = mid
                else:
                    hi_k = mid
            return 0.5 * (lo + hi_k)
        prev = kk
        kk = kk + 0.05 if kk < 16 else kk * 1.01
    return None


def trivial_pairwise(rows):
    """Baseline: the k=1 winner of a pair is predicted to win at every k."""
    by = {}
    for r in rows:
        by.setdefault(r["dataset"], []).append(r)
    hit = tot = 0
    for ds, rs in by.items():
        idx = [r["index"] for r in rs]
        for i in range(len(idx)):
            for j in range(i + 1, len(idx)):
                a, b = idx[i], idx[j]
                arow = next(r for r in rs if r["index"] == a)
                brow = next(r for r in rs if r["index"] == b)
                pick_a = arow["tp"][KS[0]] > brow["tp"][KS[0]]
                for k in KS:
                    truth = arow["tp"][k] > brow["tp"][k]
                    hit += int(pick_a == truth)
                    tot += 1
    return hit, tot


def cmd_model(args):
    lat, raw = measured_latencies()
    print("footprint latencies (ns):", {k: round(v, 2) for k, v in lat.items()})
    counters = load_counters(args.counters, args.tlb)
    small = load_small(args.small)
    rows = build_cells(args.datasets, counters, small, args.n, args.shape, args.kind)
    if not rows:
        raise SystemExit("no cells: run `counters` and `sweep` first")
    for r in rows:
        r["c_est"] = r["ipq"] * 0.75 / GHZ
        print(f"  {r['dataset']:12s} {r['index']:10s} d={r['d']:6.2f} dram={r['dram']:6.2f}"
              f" walk={r['walk']:6.2f} ipq={r['ipq']:8.1f} c_est={r['c_est']:7.1f}"
              f" T1={r['t_serial1']:8.1f} S_meas={r['t'][KS[-1]] / KS[-1]:7.1f}")
    lines = []
    out = {}

    # --- pre-registered forms ---
    for which in ("a", "b"):
        th, val = fit_simple(rows, which)
        rms = math.sqrt(val)
        lines.append(f"form ({which}) fitted on all cells: theta={[round(x, 3) for x in th]}"
                     f" rms_log={rms:.3f}")
        for held in sorted({r["dataset"] for r in rows}):
            train = [r for r in rows if r["dataset"] != held]
            test = [r for r in rows if r["dataset"] == held]
            thh, _ = fit_simple(train, which)
            errs = np.concatenate([rel_errors(simple_form(r, thh, which), r["t"]) for r in test])
            acc, _ = ranking_report(test, lambda r, thh=thh, w=which: simple_form(r, thh, w),
                                    f"  holdout {held} form {which}", lines)
            lines.append(f"    mean|rel| {np.mean(np.abs(errs)) * 100:5.1f}%"
                         f" p90|rel| {np.percentile(np.abs(errs), 90) * 100:5.1f}%")
    out["forms"] = lines

    # --- structural roof line ---
    lines.append("")
    (cpi, ltxn, qq), val = fit_roof(rows, fit_q=True)
    lines.append(f"roof line fitted on all cells: CPI={cpi:.3f} L_txn={ltxn:.2f} ns q={qq:.2f}"
                 f" rms_log={math.sqrt(val):.3f}")
    out["roof_all"] = dict(cpi=cpi, ltxn=ltxn, q=qq)
    for held in sorted({r["dataset"] for r in rows}):
        train = [r for r in rows if r["dataset"] != held]
        test = [r for r in rows if r["dataset"] == held]
        (cpi_h, ltxn_h, q_h), _ = fit_roof(train, fit_q=True)
        errs = np.concatenate([rel_errors(roof(r, cpi_h, ltxn_h, q=q_h), r["t"]) for r in test])
        acc, misses = ranking_report(test, lambda r, a=cpi_h, b=ltxn_h, c=q_h: roof(r, a, b, q=c),
                                     f"  holdout {held} roof (CPI={cpi_h:.3f},L={ltxn_h:.2f},"
                                     f"q={q_h:.2f})", lines)
        lines.append(f"    mean|rel| {np.mean(np.abs(errs)) * 100:5.1f}%"
                     f" p90|rel| {np.percentile(np.abs(errs), 90) * 100:5.1f}%"
                     f" max|rel| {np.max(np.abs(errs)) * 100:5.1f}%")
        for m in misses:
            lines.append(f"      miss ds={m[0]} k={m[1]} {m[2]} vs {m[3]}"
                         f" measured ratio {m[4]} predicted {m[5]}")
        out[held] = dict(cpi=cpi_h, ltxn=ltxn_h, q=q_h,
                         mean_abs_rel=float(np.mean(np.abs(errs))))
    acc, misses = ranking_report(rows, lambda r: roof(r, cpi, ltxn, q=qq), "  all cells roof", lines)
    hit, tot = trivial_pairwise(rows)
    lines.append(f"  trivial 'k=1 winner stays winner' pairwise {hit}/{tot} = {100.0 * hit / tot:5.1f}%")

    # (1a) non-degenerate winner task: only the binary/eytzinger cells where the
    # measured winner changes with k, so the trivial heuristic cannot score 100.
    w_hit, w_tot, w_base = winner_on_changing_cells(rows, lambda r: roof(r, cpi, ltxn, q=qq))
    lines.append("")
    lines.append("non-degenerate winner task (binary vs eytzinger, all k >= 2, all datasets):")
    lines.append(f"  model {w_hit}/{w_tot} = {100.0 * w_hit / w_tot:5.1f}%"
                 f"   trivial k=1-winner {w_base}/{w_tot} = {100.0 * w_base / w_tot:5.1f}%")
    # (1b) per pair ordering accuracy
    lines.append("")
    lines.append("pairwise ordering accuracy per index pair (model / trivial), pooled over datasets:")
    pt = pair_accuracy(rows, lambda r: roof(r, cpi, ltxn, q=qq))
    for (a, b), cell in sorted(pt.items(), key=lambda kv: kv[1][0] / kv[1][1]):
        lines.append(f"  {a + ' vs ' + b:22s} model {cell[0]:3d}/{cell[1]:3d} ="
                     f" {100.0 * cell[0] / cell[1]:5.1f}%   trivial {cell[2]:3d}/{cell[3]:3d} ="
                     f" {100.0 * cell[2] / cell[3]:5.1f}%")

    # (3) does the model predict the crossing location?
    lines.append("")
    lines.append("predicted vs measured crossing location, binary vs eytzinger, per holdout:")
    kgrid = KS
    for held in sorted({r["dataset"] for r in rows}):
        train = [r for r in rows if r["dataset"] != held]
        (cpi_h, ltxn_h, q_h), trainval = fit_roof(train, fit_q=True)
        test = [r for r in rows if r["dataset"] == held]
        ra = next(r for r in test if r["index"] == "binary")
        rb = next(r for r in test if r["index"] == "eytzinger")
        pa = lambda x, rr=ra, a=cpi_h, b_=ltxn_h, c=q_h: roof_at(rr, a, b_, x, q=c)
        pb = lambda x, rr=rb, a=cpi_h, b_=ltxn_h, c=q_h: roof_at(rr, a, b_, x, q=c)
        kpred = predicted_kstar(pa, pb)
        meas = first_crossing({k: ra["tp"][k] for k in kgrid}, {k: rb["tp"][k] for k in kgrid}, kgrid)
        idx_p = min(range(len(kgrid)), key=lambda i: abs(kgrid[i] - (kpred or 0)))
        idx_m = kgrid.index(meas) if meas in kgrid else None
        ok = (idx_m is not None and abs(idx_p - idx_m) <= 1)
        lines.append(f"  {held:13s} predicted k*={kpred if kpred is None else round(kpred, 2)}"
                     f"  measured k*={meas}  grid step {idx_p} vs {idx_m}"
                     f"  within +/-1 step: {ok}"
                     f"  (training residual rms_log={math.sqrt(trainval):.3f})")
    for m in misses:
        lines.append(f"    miss ds={m[0]} k={m[1]} {m[2]} vs {m[3]}"
                     f" measured ratio {m[4]} predicted {m[5]}")
    out["trivial_pairwise"] = [hit, tot]
    # residual structure: error vs measured page walks per query
    lines.append("")
    lines.append("residual structure of the roof line, by index (mean signed rel error):")
    for ix in STEPPERS:
        e = np.concatenate([rel_errors(roof(r, cpi, ltxn, q=qq), r["t"])
                            for r in rows if r["index"] == ix])
        wk = statistics.mean([r["walk"] / r["d"] for r in rows if r["index"] == ix])
        lines.append(f"  {ix:10s} mean rel {np.mean(e) * 100:+6.1f}%  sd {np.std(e) * 100:5.1f}%"
                     f"  walks/probe {wk:5.2f}")
    for ln in lines:
        print(ln)
    os.makedirs(RES, exist_ok=True)
    with open(os.path.join(RES, "model_fit.txt"), "w") as fh:
        fh.write("\n".join(lines) + "\n")
    with open(os.path.join(RES, "model_fit.json"), "w") as fh:
        json.dump(out, fh, indent=1)


def cmd_synth_eval(args):
    """Falsification: fit on real data only, predict the synthetic winners."""
    counters_real = load_counters(args.counters, args.tlb)
    small = load_small(args.small)
    real = build_cells(args.datasets, counters_real, small, args.n, args.shape, args.kind)
    (cpi, ltxn, qq), val = fit_roof(real, fit_q=True)
    print(f"fitted on real data only ({len(real)} cells): CPI={cpi:.3f} L_txn={ltxn:.2f}"
          f" q={qq:.2f} rms_log={math.sqrt(val):.3f}")
    syn_counters = load_counters(args.synth_counters, None)
    syn = build_cells(args.synthetic, syn_counters, {}, args.synth_n, args.shape, args.kind)
    if not syn:
        raise SystemExit("no synthetic cells")
    for r in syn:
        r["c_est"] = r["ipq"] * cpi / GHZ
    errs = np.concatenate([rel_errors(roof(r, cpi, ltxn, q=qq), r["t"]) for r in syn])
    print(f"synthetic cells: {len(syn)}  mean|rel| {np.mean(np.abs(errs)) * 100:5.1f}%"
          f"  p90 {np.percentile(np.abs(errs), 90) * 100:5.1f}%")
    lines = []
    ranking_report(syn, lambda r: roof(r, cpi, ltxn, q=qq), "synthetic roof", lines)
    hit, tot = trivial_pairwise(syn)
    lines.append(f"trivial 'k=1 winner stays winner' pairwise {hit}/{tot} ="
                 f" {100.0 * hit / tot:5.1f}%")
    w_hit, w_tot, w_base = winner_on_changing_cells(syn, lambda r: roof(r, cpi, ltxn, q=qq))
    lines.append(f"non-degenerate binary/eytzinger task k>=2: model {w_hit}/{w_tot} ="
                 f" {100.0 * w_hit / w_tot:5.1f}%  trivial {w_base}/{w_tot} ="
                 f" {100.0 * w_base / w_tot:5.1f}%")
    pt = pair_accuracy(syn, lambda r: roof(r, cpi, ltxn, q=qq))
    for (a, b), cell in sorted(pt.items(), key=lambda kv: kv[1][0] / kv[1][1]):
        lines.append(f"  {a + ' vs ' + b:22s} model {cell[0]:3d}/{cell[1]:3d} ="
                     f" {100.0 * cell[0] / cell[1]:5.1f}%   trivial {cell[2]:3d}/{cell[3]:3d} ="
                     f" {100.0 * cell[2] / cell[3]:5.1f}%")
    for ds in sorted({r["dataset"] for r in syn}):
        rs = [r for r in syn if r["dataset"] == ds]
        e = np.concatenate([rel_errors(roof(r, cpi, ltxn, q=qq), r["t"]) for r in rs])
        meas = {r["index"]: {k: r["tp"][k] for k in KS} for r in rs}
        wins = {k: max(meas, key=lambda i: meas[i][k]) for k in KS}
        pred = {k: max(((r["index"], r["tp"][k]) for r in rs))[0] for k in KS}
        pred = {}
        for k in KS:
            pred[k] = max((r["index"] for r in rs),
                          key=lambda i: next(x for x in rs if x["index"] == i)["tp"][k])
        pw = {k: max((r["index"] for r in rs),
                     key=lambda i: 1.0 / roof(next(x for x in rs if x["index"] == i),
                                              cpi, ltxn, q=qq)[k]) for k in KS}
        agree = sum(int(pw[k] == wins[k]) for k in KS)
        lines.append(f"  {ds:11s} mean|rel| {np.mean(np.abs(e)) * 100:5.1f}%"
                     f"  top1 {agree}/{len(KS)}  measured winner per k:"
                     f" {[wins[k][:3] for k in KS]}")
    print("\n".join(lines))
    with open(os.path.join(RES, "synthetic_eval.txt"), "w") as fh:
        fh.write("\n".join(lines) + "\n")


# --------------------------------------------------------------------------
# crossover k* with bootstrap over repetitions
# --------------------------------------------------------------------------
def tp_series(rec, ix, shape, kind, k_list, reps=None, seed=0):
    """median throughput per k, optionally resampling repetitions."""
    out = {}
    for k in k_list:
        rr = reps_of(rec, ix, shape, k, kind)
        if not rr:
            continue
        vals = [r["throughput_q_per_ns"] for r in rr]
        if reps is not None:
            pick = [vals[i] for i in reps]
            out[k] = statistics.median(pick)
        else:
            out[k] = statistics.median(vals)
    return out


def first_crossing(a, b, k_list):
    """Smallest k where sign(a-b) differs from the sign at k=1."""
    sign0 = a[k_list[0]] - b[k_list[0]]
    for k in k_list[1:]:
        if k not in a or k not in b:
            continue
        d = a[k] - b[k]
        if sign0 == 0:
            sign0 = d
            continue
        if d == 0 or (d > 0) != (sign0 > 0):
            return k
    return None


def cmd_crossover(args):
    rng = np.random.default_rng(11)
    pairs = [("binary", "rmi"), ("binary", "pgm"), ("eytzinger", "rmi"),
             ("eytzinger", "pgm"), ("pgm", "rmi"), ("binary", "eytzinger")]
    print(f"{'dataset':13s} {'pair':22s} {'gain@1':>7s} {'gain@64':>8s} {'k*':>5s} {'k* 95% CI':>14s}")
    out_rows = []
    for ds in args.datasets:
        rec = load_sweep(ds, args.n)
        n_rep = meta(rec)["reps"]
        for x, y in pairs:
            a = tp_series(rec, x, args.shape, args.kind, KS)
            b = tp_series(rec, y, args.shape, args.kind, KS)
            if not a or not b:
                continue
            kstar = first_crossing(a, b, KS)
            boots = []
            for _ in range(args.boot):
                idx = list(rng.integers(0, n_rep, n_rep))
                ab = tp_series(rec, x, args.shape, args.kind, KS, reps=idx)
                bb = tp_series(rec, y, args.shape, args.kind, KS, reps=idx)
                boots.append(first_crossing(ab, bb, KS))
            seen = [k for k in boots if k is not None]
            ci = "none" if not seen else f"[{min(seen)}, {max(seen)}]"
            frac = len(seen) / len(boots)
            g1 = a[1] / b[1]
            g64 = a[KS[-1]] / b[KS[-1]]
            print(f"{ds:13s} {x + ' vs ' + y:22s} {g1:7.3f} {g64:8.3f} "
                  f"{str(kstar):>5s} {ci:>14s} p(cross)={frac:.2f}")
            out_rows.append(dict(dataset=ds, a=x, b=y, gain_k1=g1, gain_k64=g64,
                                 kstar=kstar, ci=ci, p_cross=frac))
    with open(os.path.join(RES, "crossover.json"), "w") as fh:
        json.dump(out_rows, fh, indent=1)


# --------------------------------------------------------------------------
# figure
# --------------------------------------------------------------------------

def cmd_plot_paper(args):
    """Compact 3.5 by 2.4 inch panel sized for a 0.49 linewidth inclusion.

    Font sizes are fixed at 9 pt ticks, 10 pt axis labels and title, 9 pt legend,
    and the PDF embeds TrueType so the tick digits stay readable after the
    document shrinks the figure to 0.49 of a 140 mm text block.
    """
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.lines import Line2D

    plt.rcParams.update({
        "pdf.fonttype": 42,
        "ps.fonttype": 42,
        "font.size": 9,
        "axes.labelsize": 10,
        "axes.titlesize": 10,
        "xtick.labelsize": 9,
        "ytick.labelsize": 9,
        "legend.fontsize": 9,
    })
    os.makedirs(args.outdir, exist_ok=True)
    counters_real = load_counters(args.counters, args.tlb)
    small = load_small(args.small)
    allrows = build_cells(args.datasets, counters_real, small, args.n, args.shape, args.kind)
    (cpi, ltxn, qq), _ = fit_roof(allrows, fit_q=True)
    print(f"paper panels: CPI={cpi:.3f} L_txn={ltxn:.2f} q={qq:.2f}")
    colors = {"binary": "#1f77b4", "eytzinger": "#ff7f0e", "pgm": "#2ca02c", "rmi": "#d62728"}
    emphasis = {"binary", "eytzinger"}
    xticks = [1, 2, 4, 16, 64]
    for ds in args.datasets:
        rec = load_sweep(ds, args.n)
        c = cells(rec, kind=args.kind)
        fig, axes = plt.subplots(1, 2, figsize=(3.5, 2.4))
        for ix in STEPPERS:
            xs = [k for k in KS if (ix, args.shape, k) in c]
            t = [c[(ix, args.shape, k)]["mean_ns_median"] for k in xs]
            tp = [c[(ix, args.shape, k)]["throughput_q_per_ns_median"] * 1000.0 for k in xs]
            hot = ix in emphasis
            for ax, ys in ((axes[0], t), (axes[1], tp)):
                ax.plot(xs, ys, "-o", color=colors[ix], markersize=3.2,
                        linewidth=1.5 if hot else 1.0,
                        alpha=1.0 if hot else 0.55, zorder=4 if hot else 3)
            row = next((r for r in allrows if r["dataset"] == ds and r["index"] == ix), None)
            if row is not None:
                pr = roof(row, cpi, ltxn, q=qq)
                axes[0].plot(xs, [pr[k] for k in xs], "--", color="0.25", linewidth=0.7,
                             alpha=0.75, zorder=2)
                axes[1].plot(xs, [k / pr[k] * 1000.0 for k in xs], "--", color="0.25",
                             linewidth=0.7, alpha=0.75, zorder=2)
        floor = null_floor(rec)
        fx = sorted(floor)
        axes[0].plot(fx, [floor[k] for k in fx], ":", color="0.55", linewidth=0.8, zorder=1)
        for ax, ylab in ((axes[0], "$T(k)$ [ns]"), (axes[1], "TP($k$) [M q/s]")):
            ax.axvline(args.kstar, color="0.35", linestyle=":", linewidth=0.8, zorder=1)
            ax.set_xscale("log", base=2)
            ax.set_yscale("log")
            ax.set_xticks(xticks)
            ax.set_xticklabels([str(v) for v in xticks])
            ax.minorticks_off()
            ax.set_xlabel("lane depth $k$")
            ax.set_ylabel(ylab)
            ax.set_title(ds.replace("_", " "), pad=3)
            ax.grid(True, which="major", alpha=0.22, linewidth=0.5)
            ax.tick_params(length=2.5, pad=1.5)
        for ax in axes:
            ax.set_xlim(0.85, 90)
        lo, hi = axes[0].get_ylim()
        axes[0].set_ylim(lo * 0.72, hi * 1.5)
        axes[1].set_ylim(1.0, 10.0)
        axes[1].set_yticks([1, 2, 3, 5, 10])
        axes[1].set_yticklabels(["1", "2", "3", "5", "10"])
        axes[0].annotate(f"$k^*$={args.kstar:g}",
                         xy=(args.kstar, axes[0].get_ylim()[1] * 0.62),
                         xytext=(2.5, 0.0), textcoords="offset points", fontsize=8,
                         color="0.25", ha="left", va="center",
                         bbox=dict(boxstyle="round,pad=0.15", facecolor="white",
                                   edgecolor="none", alpha=0.85))
        handles = [Line2D([], [], color=colors[ix], marker="o", markersize=3.2,
                          linewidth=1.4, label=ix) for ix in STEPPERS]
        handles.append(Line2D([], [], color="0.25", linestyle="--", linewidth=0.7,
                              label="roofline"))
        handles.append(Line2D([], [], color="0.55", linestyle=":", linewidth=0.8,
                              label="null floor"))
        fig.legend(handles=handles, loc="lower center", ncol=3, frameon=False,
                   handlelength=1.6, columnspacing=1.0, handletextpad=0.5,
                   borderaxespad=0.0, bbox_to_anchor=(0.5, 0.005))
        fig.tight_layout(rect=(0.0, 0.115, 1.0, 1.0), w_pad=0.6)
        stem = f"trackA_{ds}_{args.shape}"
        pdf = os.path.join(args.outdir, stem + ".pdf")
        png = os.path.join(args.outdir, stem + ".png")
        fig.savefig(pdf)
        fig.savefig(png, dpi=150)
        plt.close(fig)
        print("wrote", pdf, os.path.getsize(pdf), "bytes")


def cmd_plot(args):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    os.makedirs(RES, exist_ok=True)
    counters_real = load_counters(args.counters, args.tlb)
    small = load_small(args.small)
    allrows = build_cells(args.datasets, counters_real, small, args.n, args.shape, args.kind)
    for r in allrows:
        r["c_est"] = r["ipq"] * 0.582 / GHZ
    (cpi, ltxn, qq), _ = fit_roof(allrows, fit_q=True)
    print(f"plot overlay constants CPI={cpi:.3f} L_txn={ltxn:.2f} q={qq:.2f}")
    for ds in args.datasets:
        rec = load_sweep(ds, args.n)
        c = cells(rec, kind=args.kind)
        fig, axes = plt.subplots(1, 2, figsize=(11.0, 4.2))
        for ix in STEPPERS:
            xs = [k for k in KS if (ix, args.shape, k) in c]
            t = [c[(ix, args.shape, k)]["mean_ns_median"] for k in xs]
            tp = [c[(ix, args.shape, k)]["throughput_q_per_ns_median"] * 1000.0 for k in xs]
            axes[0].plot(xs, t, "o-", label=ix, markersize=4)
            axes[1].plot(xs, tp, "o-", label=ix, markersize=4)
            row = next((r for r in allrows if r["dataset"] == ds and r["index"] == ix), None)
            if row is not None:
                pr = roof(row, cpi, ltxn, q=qq)
                pk = [k for k in xs]
                axes[0].plot(pk, [pr[k] for k in pk], "k--", linewidth=0.9, alpha=0.7)
                axes[1].plot(pk, [k / pr[k] * 1000.0 for k in pk], "k--", linewidth=0.9, alpha=0.7)
        floor = null_floor(rec)
        fx = sorted(floor)
        axes[0].plot(fx, [floor[k] for k in fx], "k:", label="null stepper floor")
        for ax, ylab, title in ((axes[0], "per lane latency T(k) [ns]",
                                 "latency"),
                                (axes[1], "throughput TP(k) [M query/s]", "throughput")):
            ax.set_xscale("log", base=2)
            ax.set_yscale("log")
            ax.set_xlabel("concurrency depth k (lanes)")
            ax.set_ylabel(ylab)
            ax.set_title(f"{ds} n={meta(rec)['n'] // 1000000}M, {args.shape}, {args.kind}")
            ax.grid(True, which="both", alpha=0.25)
        axes[0].plot([], [], "k--", label="model T(k)")
        axes[1].plot([], [], "k--", label="model TP(k)")
        axes[1].legend(fontsize=8)
        fig.tight_layout()
        out = os.path.join(RES, f"trackA_{ds}_{args.shape}.pdf")
        fig.savefig(out)
        fig.savefig(out.replace(".pdf", ".png"), dpi=110)
        plt.close(fig)
        print("wrote", out)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("control")
    p.add_argument("--receipts", nargs="+", default=[
        os.path.join(ART, "control_instructions.json"),
        os.path.join(ART, "control_instructions_eytzinger.json")])
    p.set_defaults(func=cmd_control)

    p = sub.add_parser("sweep")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--n", type=int, default=50000000)
    p.set_defaults(func=cmd_sweep)

    p = sub.add_parser("counters")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--indexes", nargs="+", default=STEPPERS)
    p.add_argument("--ks", nargs="+", type=int, default=[1, 32])
    p.add_argument("--iters", type=int, default=20)
    p.add_argument("--reps", type=int, default=3)
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--out", default="counters_50m.json")
    p.add_argument("--events", nargs="+", default=PERF_EVENTS)
    p.add_argument("--dir", default=DATA)
    p.add_argument("--template", default="{dir}/{ds}_200M_uint64.bin")
    p.set_defaults(func=cmd_counters)

    p = sub.add_parser("features")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--counters", default="counters_50m.json")
    p.add_argument("--out", default="features_50m.csv")
    p.set_defaults(func=cmd_features)

    p = sub.add_parser("synth")
    p.add_argument("--kinds", nargs="+", default=["pareto", "lognormal", "piecewise", "noisystep"])
    p.add_argument("--n", type=int, default=20000000)
    p.add_argument("--seed", type=int, default=20261223)
    p.set_defaults(func=cmd_synth)

    p = sub.add_parser("model")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--shape", default="serialized")
    p.add_argument("--kind", default="existing")
    p.add_argument("--counters", default="counters_50m.json")
    p.add_argument("--tlb", default="counters_tlb_50m.json")
    p.add_argument("--small", nargs="+", default=["small_n_2000.json", "small_n_5000.json",
                                                  "small_n_50000.json"])
    p.set_defaults(func=cmd_model)

    p = sub.add_parser("synth_eval")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--synthetic", nargs="+",
                   default=["pareto", "lognormal", "piecewise", "noisystep"])
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--synth-n", type=int, default=20000000)
    p.add_argument("--shape", default="serialized")
    p.add_argument("--kind", default="existing")
    p.add_argument("--counters", default="counters_50m.json")
    p.add_argument("--tlb", default="counters_tlb_50m.json")
    p.add_argument("--synth-counters", default="counters_synth_20m.json")
    p.add_argument("--small", nargs="+", default=["small_n_2000.json", "small_n_5000.json",
                                                  "small_n_50000.json"])
    p.set_defaults(func=cmd_synth_eval)

    p = sub.add_parser("crossover")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--shape", default="serialized")
    p.add_argument("--kind", default="existing")
    p.add_argument("--boot", type=int, default=2000)
    p.set_defaults(func=cmd_crossover)

    p = sub.add_parser("plot")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--shape", default="serialized")
    p.add_argument("--kind", default="existing")
    p.add_argument("--counters", default="counters_50m.json")
    p.add_argument("--tlb", default="counters_tlb_50m.json")
    p.add_argument("--small", nargs="+", default=["small_n_2000.json", "small_n_5000.json",
                                                  "small_n_50000.json"])
    p.set_defaults(func=cmd_plot)

    p = sub.add_parser("plot_paper")
    p.add_argument("--datasets", nargs="+", default=DATASETS)
    p.add_argument("--n", type=int, default=50000000)
    p.add_argument("--shape", default="serialized")
    p.add_argument("--kind", default="existing")
    p.add_argument("--kstar", type=float, default=3.0)
    p.add_argument("--outdir", default=os.path.join(REPO, "paper", "figures", "frontier"))
    p.add_argument("--counters", default="counters_50m.json")
    p.add_argument("--tlb", default="counters_tlb_50m.json")
    p.add_argument("--small", nargs="+", default=["small_n_2000.json", "small_n_5000.json",
                                                  "small_n_50000.json"])
    p.set_defaults(func=cmd_plot_paper)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
