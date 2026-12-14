#!/usr/bin/env bash
# Benchmark driver: one SOSD dataset in memory at a time (harness loads a
# single file per invocation). Tuning (ablations, seed 777, 10M-key prefixes)
# is kept separate from held-out evaluation (seed 42, full deduped data);
# main configs (PGM eps=64, RMI B=16384/binary) are fixed for evaluation and
# ablations report sensitivity around them.
set -euo pipefail
cd "$(dirname "$0")/.."
BIN="${BIN:-./build/epsdelta_benchmark}"
OUT="${OUT:-results/benchmarks.csv}"
REP="${REP:-7}"
QPB="${QPB:-100000}"
mkdir -p results data/raw

run() { echo ">> $*"; "$@"; }

if [ "${1:-}" = "--fresh" ]; then rm -f "$OUT"; fi
touch "$OUT"

shopt -s nullglob
files=(data/raw/books_200M_uint64.bin data/raw/fb_200M_uint64.bin \
       data/raw/osm_cellids_200M_uint64.bin data/raw/wiki_ts_200M_uint64.bin)
present=()
for f in "${files[@]}"; do [ -f "$f" ] && present+=("$f"); done
if [ ${#present[@]} -eq 0 ]; then
  echo "no SOSD .bin files in data/raw/ - run scripts/download_sosd.sh first" >&2
  exit 0
fi
echo "datasets: ${present[*]}"

for f in "${present[@]}"; do
  ds="$(basename "$f" .bin)"
  echo "===== $ds ====="
  # Tuning split: PGM epsilon ablation on a 10M prefix, tuning seed.
  run "$BIN" --files "$f" --out "$OUT" --mode ablation_pgm --n 10000000 \
      --repetitions "$REP" --warmup 2 --queries-per-batch "$QPB" --seed 777
  # Tuning split: RMI bucket x last-mile grid (spec grid) on 10M prefix.
  for B in 1024 16384 262144; do
    for M in binary linear; do
      run "$BIN" --files "$f" --out "$OUT" --mode main --indexes rmi \
          --rmi-buckets "$B" --rmi-mode "$M" --n 10000000 \
          --repetitions "$REP" --warmup 2 --queries-per-batch "$QPB" --seed 777
    done
  done
  # Held-out main benchmark at full (deduped) size.
  run "$BIN" --files "$f" --out "$OUT" --mode main \
      --indexes binary,rmi,pgm,tlx --pgm-eps 64 --rmi-buckets 16384 \
      --rmi-mode binary --repetitions "$REP" --warmup 2 \
      --queries-per-batch "$QPB" --seed 42
  # Scaling ladder 1e5,1e6,1e7,full plus explicit 1e8 point (held-out seed).
  run "$BIN" --files "$f" --out "$OUT" --mode scaling \
      --indexes binary,rmi,pgm,tlx --pgm-eps 64 --rmi-buckets 16384 \
      --rmi-mode binary --repetitions "$REP" --warmup 2 \
      --queries-per-batch "$QPB" --seed 42
  run "$BIN" --files "$f" --out "$OUT" --mode main \
      --indexes binary,rmi,pgm,tlx --pgm-eps 64 --rmi-buckets 16384 \
      --rmi-mode binary --n 100000000 --repetitions "$REP" --warmup 2 \
      --queries-per-batch "$QPB" --seed 42
  # Case-study dump: per-bucket RMI errors at the evaluated configuration.
  run "$BIN" --files "$f" --rmi-buckets 16384 --rmi-mode binary \
      --case-study "results/case_${ds}.json"
done
# Merge per-dataset case-study dumps into the single raw file analyze.py reads
# (idempotent: the merged file itself is excluded on re-runs).
uv run python - <<'PYEOF' || python3 - <<'PYEOF'
import json, glob
recs = []
for p in sorted(glob.glob('results/case_*.json')):
    if p.endswith('case_studies_raw.json'):
        continue
    d = json.load(open(p))
    recs += d if isinstance(d, list) else [d]
json.dump(recs, open('results/case_studies_raw.json', 'w'))
print(f"merged {len(recs)} case-study records")
PYEOF
import json, glob
recs = []
for p in sorted(glob.glob('results/case_*.json')):
    if p.endswith('case_studies_raw.json'):
        continue
    d = json.load(open(p))
    recs += d if isinstance(d, list) else [d]
json.dump(recs, open('results/case_studies_raw.json', 'w'))
print(f"merged {len(recs)} case-study records")
PYEOF
echo "benchmarks written to $OUT ($(wc -l < "$OUT") lines)"
