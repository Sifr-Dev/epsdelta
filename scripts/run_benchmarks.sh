#!/usr/bin/env bash
# Benchmark driver: one SOSD dataset in memory at a time (harness loads a
# single file per invocation). Tuning (ablations, seed 777, 10M-key prefixes)
# is kept separate from held-out evaluation (seed 42, full deduped data);
# main configs (PGM eps=64, RMI B=16384/binary) are fixed for evaluation and
# ablations report sensitivity around them.
#
# The CSV has no mode/seed column, so every (dataset,n,index,config,kind)
# group must be produced by exactly ONE invocation (REP rows). Per dataset:
#   (a) tuning ablations at 10M (seed 777) -- includes the main configs
#       (PGM eps=64, RMI buckets=16384/binary) at n=10^7;
#   (b) ONE held-out main run at full deduped N (seed 42, no --n);
#   (c) scaling points strictly below deduped N via --mode main --n
#       {1e5,1e6,1e7,1e8} (seed 42) -- never the full endpoint, which (b)
#       already covers, and never --mode scaling (it includes full).
#       At n=10^7 only binary,tlx run here: pgm/rmi at their main configs
#       are already covered at 10M by (a), so a full-index ladder run at
#       10M would duplicate those groups (14 rows instead of 7).
# Datasets here are 90M-200M deduped, well above the 10M tuning prefix.
set -euo pipefail
cd "$(dirname "$0")/.."
BIN="${BIN:-./build/epsdelta_benchmark}"
OUT="${OUT:-results/benchmarks.csv}"
REP="${REP:-7}"
QPB="${QPB:-100000}"
mkdir -p results data/raw

run() { echo ">> $*"; "$@"; }

# Deduped key count of a sorted SOSD .bin, printed on stdout. Streaming
# mmap scan (chunked; a 200M-key file is never loaded wholesale): SOSD
# inputs are sorted, so the unique count is the number of value changes
# (+1), matching the harness's sort+dedup for sorted inputs. Honors the
# 8-byte SOSD count header when present (same detection as subsample.py).
DEDUP_PY="$(cat <<'PYEOF'
import mmap, os, struct, sys
path = sys.argv[1]
size = os.path.getsize(path)
elem = 4 if "_uint32" in os.path.basename(path) else 8
code = "I" if elem == 4 else "Q"
offset = 0
if size >= 8:
    with open(path, "rb") as fh:
        head = fh.read(8)
    (count,) = struct.unpack("<Q", head)
    if (size - 8) % elem == 0 and count == (size - 8) // elem:
        offset = 8
total = (size - offset) // elem if size > offset else 0
if total == 0:
    print(0)
    raise SystemExit
uniq = 0
prev = None
try:
    import numpy as np
    arr = np.memmap(path, dtype=np.dtype("<u8" if elem == 8 else "<u4"),
                    mode="r", offset=offset, shape=(total,))
    for s in range(0, total, 1 << 20):
        chunk = arr[s:s + (1 << 20)]
        if len(chunk) == 0:
            continue
        uniq += int(np.count_nonzero(chunk[1:] != chunk[:-1]))
        uniq += 1 if (prev is None or chunk[0] != prev) else 0
        prev = chunk[-1].item()
    del arr
except ImportError:
    from array import array
    with open(path, "rb") as fh:
        mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
        try:
            for s in range(0, total, 1 << 20):
                e = min(total, s + (1 << 20))
                buf = array(code)
                buf.frombytes(mm[offset + s * elem:offset + e * elem])
                if sys.byteorder != "little":
                    buf.byteswap()
                for v in buf:
                    if prev is None or v != prev:
                        uniq += 1
                    prev = v
        finally:
            mm.close()
print(uniq)
PYEOF
)"

deduped_count() { # $1 = SOSD .bin file; prints its deduped key count
  if [ -x .venv/bin/python ]; then
    if printf '%s\n' "$DEDUP_PY" | .venv/bin/python - "$1"; then return 0; fi
    echo "warning: .venv python dedup scan failed for $1; retrying with uv/python3" >&2
  fi
  if command -v uv >/dev/null 2>&1; then
    if printf '%s\n' "$DEDUP_PY" | uv run python - "$1"; then return 0; fi
    echo "warning: uv python dedup scan failed for $1; retrying with python3" >&2
  fi
  printf '%s\n' "$DEDUP_PY" | python3 - "$1"
}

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
  nd="$(deduped_count "$f")"
  case "$nd" in
    ''|*[!0-9]*) echo "error: could not determine deduped count for $f (got '$nd')" >&2; exit 1 ;;
  esac
  if [ "$nd" -le 0 ]; then
    echo "error: $f has no keys (deduped count 0)" >&2
    exit 1
  fi
  echo "===== $ds (deduped N=$nd) ====="
  # (a) Tuning split: PGM epsilon ablation on a 10M prefix, tuning seed.
  #     (Includes the main config eps=64 at 10M; see ladder note in (c).)
  run "$BIN" --files "$f" --out "$OUT" --mode ablation_pgm --n 10000000 \
      --repetitions "$REP" --warmup 2 --queries-per-batch "$QPB" --seed 777
  # Tuning split: RMI bucket x last-mile grid (spec grid) on 10M prefix.
  #     (Includes the main config buckets=16384/binary at 10M; see (c).)
  for B in 1024 16384 262144; do
    for M in binary linear; do
      run "$BIN" --files "$f" --out "$OUT" --mode main --indexes rmi \
          --rmi-buckets "$B" --rmi-mode "$M" --n 10000000 \
          --repetitions "$REP" --warmup 2 --queries-per-batch "$QPB" --seed 777
    done
  done
  # (b) ONE held-out main benchmark at full (deduped) size (no --n: the
  #     harness sorts+dedups internally, so its n is exactly nd).
  run "$BIN" --files "$f" --out "$OUT" --mode main \
      --indexes binary,rmi,pgm,tlx --pgm-eps 64 --rmi-buckets 16384 \
      --rmi-mode binary --repetitions "$REP" --warmup 2 \
      --queries-per-batch "$QPB" --seed 42
  # (c) Scaling points strictly below deduped N via --mode main --n
  #     (held-out seed). NOT --mode scaling and NOT any n >= nd: the
  #     full endpoint is already covered by (b), and at 10M pgm/rmi at
  #     their main configs are already covered by (a). Hence each
  #     (dataset,n,index,config,kind) group gets exactly one invocation.
  for n in 100000 1000000 10000000 100000000; do
    if [ "$n" -lt "$nd" ]; then
      if [ "$n" -eq 10000000 ]; then
        run "$BIN" --files "$f" --out "$OUT" --mode main \
            --indexes binary,tlx --pgm-eps 64 --rmi-buckets 16384 \
            --rmi-mode binary --n "$n" --repetitions "$REP" --warmup 2 \
            --queries-per-batch "$QPB" --seed 42
      else
        run "$BIN" --files "$f" --out "$OUT" --mode main \
            --indexes binary,rmi,pgm,tlx --pgm-eps 64 --rmi-buckets 16384 \
            --rmi-mode binary --n "$n" --repetitions "$REP" --warmup 2 \
            --queries-per-batch "$QPB" --seed 42
      fi
    fi
  done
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
