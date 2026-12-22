#!/usr/bin/env bash
# Phase 2 tail-latency driver: per-query latency sampling at full deduped N
# (held-out seed 42, main configurations) for the SOSD datasets present in
# data/raw/. One dataset per harness invocation to bound RAM.
#
# Every sampled query is verified against the std::lower_bound oracle BEFORE
# it is timed (the harness's tail-mode correctness gate); any mismatch aborts
# the run with a non-zero exit, so no unverified latency row can be produced.
#
# Outputs (append-only; use --fresh to start clean):
#   results/tail_latency_raw.csv      one row per (group, sampled query)
#   results/tail_metadata.jsonl       one JSON line per group (calibration,
#                                     timer overhead, build ms, gate result)
#
# Usage: scripts/run_tail.sh [--fresh]
set -euo pipefail
cd "$(dirname "$0")/.."
BIN="${BIN:-./build/epsdelta_benchmark}"
OUT="${OUT:-results/tail_latency_raw.csv}"
META="${META:-results/tail_metadata.jsonl}"
TQ="${TQ:-100000}"          # per-query samples per (kind, config)
SEED="${SEED:-42}"          # held-out seed, same as the main benchmark
REP_NOTE="tail mode: one build per config, verification pass doubles as warmup"

mkdir -p results data/raw

if [ "${1:-}" = "--fresh" ]; then
  rm -f "$OUT" "$META"
fi

shopt -s nullglob
files=(data/raw/books_200M_uint64.bin data/raw/fb_200M_uint64.bin \
       data/raw/osm_cellids_200M_uint64.bin data/raw/wiki_ts_200M_uint64.bin)
present=()
for f in "${files[@]}"; do [ -f "$f" ] && present+=("$f"); done
if [ ${#present[@]} -eq 0 ]; then
  echo "no SOSD .bin files in data/raw/ - run scripts/download_sosd.sh first" >&2
  exit 0
fi
echo "tail datasets: ${present[*]}"
echo "tail queries per group: $TQ, seed: $SEED ($REP_NOTE)"

for f in "${present[@]}"; do
  ds="$(basename "$f" .bin)"
  echo "===== $ds ====="
  "$BIN" --files "$f" --mode tail --out "$OUT" --meta "$META" \
      --tail-queries "$TQ" --seed "$SEED" \
      --indexes binary,rmi,pgm,tlx --pgm-eps 64 --rmi-buckets 16384 \
      --rmi-mode binary
done

echo "tail latency written to $OUT ($(wc -l < "$OUT") lines), metadata to $META"
