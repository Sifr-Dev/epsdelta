#!/usr/bin/env python3
"""falsify_gen: deterministic synthetic key generators for the falsification pass.

Writes sorted, deduplicated little-endian uint64 files outside the repo, under
/home/sifr/.capy/work/epsdelta-data/synthetic/, with a .md5 sidecar so a rerun
can be checked.

Distributions produced:

  gap    50,000,000 keys in four dense clusters separated by huge empty spans.
         Cluster j starts at base_j = j * (2^62); inside a cluster the keys are
         drawn uniformly from a span of 8e8 values, which packs 12.5M keys into
         about 2^30 consecutive values and leaves about 2^62 of empty value
         space between clusters. Queried with the harness "uniform" kind
         (uniform over [min key, max key]) almost every query lands in an empty
         gap, so both layouts must descend the full depth and the answers
         concentrate on a handful of ranks; queried with "existing" it is the
         rank-uniform control. Both kinds are run so the difference between
         "queries spread over value space" and "queries spread over ranks" is
         visible instead of assumed.

Why no Zipf-over-ranks dataset here: with queries drawn uniformly over array
positions, every key is equally likely no matter how the values are
distributed, so a "Zipfian dataset" is an identity transform of a uniform one.
Zipfian and hot-set *query* skew therefore cannot be expressed through the
committed CLI, which is why scripts/falsify_skew.cpp exists.

Usage:
  scripts/falsify_gen.py gap --n 50000000 --out /home/sifr/.capy/work/epsdelta-data/synthetic/gap_50m_uint64.bin
"""
import argparse
import hashlib
import os

import numpy as np


def gen_gap(n, seed):
    rng = np.random.default_rng(seed)
    per = n // 4
    chunks = []
    for j in range(4):
        base = j * (1 << 62)
        span = 800_000_000
        vals = rng.integers(0, span, size=per, dtype=np.uint64) + np.uint64(base)
        chunks.append(vals)
    if n % 4:
        chunks.append(rng.integers(0, 800_000_000, size=n % 4, dtype=np.uint64))
    keys = np.unique(np.concatenate(chunks))
    return keys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dist", choices=("gap",))
    ap.add_argument("--n", type=int, default=50_000_000)
    ap.add_argument("--seed", type=int, default=20261223)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    keys = gen_gap(args.n, args.seed)
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    keys.astype("<u8").tofile(args.out)
    md5 = hashlib.md5(open(args.out, "rb").read()).hexdigest()
    with open(args.out + ".md5", "w") as fh:
        fh.write(f"{md5}  {os.path.basename(args.out)}\n")
    print(f"wrote {args.out}: {keys.size} unique keys, min={keys.min()}, max={keys.max()}, md5={md5}")


if __name__ == "__main__":
    main()
