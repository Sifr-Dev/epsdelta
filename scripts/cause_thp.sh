#!/usr/bin/env bash
# cause_thp.sh : TASK 3, transparent huge pages for the index allocation only.
#
# Both arms run under the SAME system THP setting (`madvise`), so nothing about
# the kernel-wide policy differs between them. The only difference is whether
# the process's own large allocations carry MADV_HUGEPAGE, which glibc does when
# GLIBC_TUNABLES=glibc.malloc.hugetlb=1 (documented, glibc 2.44 here) and does
# not when it is 0. That is exactly "madvise on the index allocation, on versus
# off", and it is per-process: no other process's page composition changes.
# The system THP knob is restored from an EXIT/INT/TERM trap.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$ROOT/build/epsdelta_frontier_kernels
DS=${DS:-/home/sifr/.capy/work/epsdelta-data/fb_200M_uint64.bin}
N=${N:-50000000}
OUTDIR=$ROOT/artifacts/proofs/frontier/cause
mkdir -p "$OUTDIR"
THP=/sys/kernel/mm/transparent_hugepage/enabled
prev_thp=$(cat "$THP")
restore() { echo "$prev_thp" | sudo -n tee "$THP" >/dev/null 2>&1 || true; }
trap restore EXIT INT TERM
echo madvise | sudo -n tee "$THP" >/dev/null 2>&1 || true
echo "# thp during sweeps: $(cat $THP)"

KS=1,2,3,4,8,32,64
for screen in s1 s2; do
  for arm in off on; do
    if [ "$arm" = on ]; then TUN=glibc.malloc.hugetlb=1; else TUN=glibc.malloc.hugetlb=0; fi
    echo "== screen $screen arm $arm tun=$TUN"
    GLIBC_TUNABLES=$TUN taskset -c 2 "$BIN" \
      --files "$DS" --n "$N" --kernels binary.serial,eytz.serial \
      --k "$KS" --queries 20000 --reps 5 --warmup 1 --kinds existing \
      --seed 42 --pin-core 2 --tag "cause_thp_${screen}_${arm}" \
      --out "$OUTDIR/thp_${screen}_${arm}.json" --csv "$OUTDIR/thp_${screen}_${arm}.csv" \
      >/dev/null 2>&1 || { echo "!! sweep failed arm=$arm screen=$screen"; exit 1; }
  done
done
echo "# thp restored to: $(cat $THP)"
