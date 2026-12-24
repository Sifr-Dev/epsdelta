#!/usr/bin/env bash
# cause_perf_arm.sh {off|on} <cause_perf.py args...>
# Runs cause_perf.py with the system THP knob at `madvise` and the process's own
# MADV_HUGEPAGE switched off or on through glibc.malloc.hugetlb. The knob is
# restored from a trap. This is the natural experiment that prices a page walk
# and an L1 DTLB miss: same binary, same queries, same k, only the page
# composition of the index allocation changes.
set -uo pipefail
ARM=${1:?usage: cause_perf_arm.sh off|on [args]}; shift
ROOT=$(cd "$(dirname "$0")/.." && pwd)
THP=/sys/kernel/mm/transparent_hugepage/enabled
prev=$(cat "$THP")
restore() { echo "$prev" | sudo -n tee "$THP" >/dev/null 2>&1 || true; }
trap restore EXIT INT TERM
echo madvise | sudo -n tee "$THP" >/dev/null 2>&1 || true
if [ "$ARM" = on ]; then export GLIBC_TUNABLES=glibc.malloc.hugetlb=1
else export GLIBC_TUNABLES=glibc.malloc.hugetlb=0; fi
echo "# arm=$ARM GLIBC_TUNABLES=$GLIBC_TUNABLES thp=$(cat $THP)"
python3 "$ROOT/scripts/cause_perf.py" "$@"
rc=$?
echo "# arm=$ARM done rc=$rc thp_restoring"
exit $rc
