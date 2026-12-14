#!/usr/bin/env bash
# download_sosd.sh -- resumable download of SOSD datasets from Harvard Dataverse.
#
# Source (pinned): Harvard Dataverse doi:10.7910/DVN/JGVF9A (dataset version 10,
# RELEASED). File list/sizes/MD5s below were read from
#   https://dataverse.harvard.edu/api/datasets/:persistentId/?persistentId=doi:10.7910/DVN/JGVF9A
# and each download URL was probed with a Range GET (bytes 0-0 -> HTTP 206,
# Content-Range total == API filesize). Plain HEAD returns 403 after the
# redirect to the pre-signed S3 URL (HEAD is not allowed on that signature);
# GET/Range GET works. See artifacts/proofs/sosd_provenance.md for the probe log.
#
# Usage (one dataset at a time):
#   ./scripts/download_sosd.sh books|fb|osm_cellids|wiki_ts|all
#   ./scripts/download_sosd.sh books32     # extra: 200M uint32 books variant
#
# Canonical mapping (what `books` means here):
#   books       -> books_200M_uint64.zst        (1,072,930,920 bytes, uint64 keys)
#   books32     -> books_200M_uint32.zst        (  580,452,341 bytes, uint32 keys)
#   fb          -> fb_200M_uint64.zst           (  313,994,338 bytes, uint64 keys)
#   osm_cellids -> osm_cellids_200M_uint64.zst  (1,205,063,374 bytes, uint64 keys)
#   wiki_ts     -> wiki_ts_200M_uint64.zst      (  116,483,593 bytes, uint64 keys)
#
# Outputs (all under data/raw/, git-ignored except data/.gitkeep):
#   <name>.zst.part   in-progress resumable download (kept across runs)
#   <name>.zst        verified compressed file (size + Dataverse MD5 checked)
#   <name>.bin        decompressed SOSD-native file (see FORMAT below)
#   SOSD_DOWNLOAD_LOG.txt   appended provenance log lines from this script
#
# FORMAT of the decompressed .bin (verified against upstream SOSD util.h
# load_data()/write_data(), learnedsystems/SOSD):
#   bytes [0,8)   : unsigned 64-bit little-endian element count N
#   bytes [8,...) : N little-endian keys (uint64, or uint32 for books32), sorted
# i.e. the .bin is NOT a pure key array; it carries the 8-byte count header
# that SOSD's loader expects. scripts/subsample.py reads exactly this format
# (and can also read/output a headerless raw array with --format raw).
#
# Behaviour:
#   - Resumable: curl -L -C - into <name>.zst.part; Dataverse/S3 honours Range.
#   - If the host retry helper exists it wraps curl:
#       $EPSDELTA_RETRY_HELPER --max-attempts $SOSD_RETRY_MAX_ATTEMPTS ...
#     (EPSDELTA_RETRY_HELPER env override; default host path
#     /home/sifr/.config/opencode/bin/retry. Default 5 attempts;
#     SOSD_RETRY_MAX_ATTEMPTS=0 means the helper's endless mode).
#     curl's own --retry also retries transient errors / 429 / 5xx.
#   - A complete, checksum-valid <name>.zst is never re-downloaded.
#   - Decompression uses zstd if available (SOSD_DECOMPRESS=0 skips it);
#     .gz inputs fall back to gzip. One dataset at a time; nothing is loaded
#     fully into RAM by this script.
#
# Env overrides:
#   EPSDELTA_RETRY_HELPER  host retry helper    (default: /home/sifr/.config/opencode/bin/retry)
#   SOSD_DATA_DIR          raw cache dir        (default: <repo>/data/raw)
#   SOSD_DECOMPRESS        0 to skip decompress (default: 1)
#   SOSD_RETRY_MAX_ATTEMPTS  retry-helper cap   (default: 5; 0 = endless)
#   SOSD_DRY_RUN           1 to print the plan and exit without downloading
set -euo pipefail

cd "$(dirname "$0")/.."
REPO_ROOT="$(pwd)"
DATA_DIR="${SOSD_DATA_DIR:-$REPO_ROOT/data/raw}"
LOG_FILE="$DATA_DIR/SOSD_DOWNLOAD_LOG.txt"
RETRY_HELPER="${EPSDELTA_RETRY_HELPER:-/home/sifr/.config/opencode/bin/retry}"
RETRY_MAX="${SOSD_RETRY_MAX_ATTEMPTS:-5}"
DECOMPRESS="${SOSD_DECOMPRESS:-1}"
DRY_RUN="${SOSD_DRY_RUN:-0}"

usage() {
  echo "usage: $0 books|fb|osm_cellids|wiki_ts|all   (extra: books32)"
  echo "  downloads one SOSD .zst dataset (resumable) into data/raw/ and decompresses it"
}

log() {
  local msg="$*"
  echo "[download_sosd] $msg"
  if [ "$DRY_RUN" != "1" ]; then
    printf '%s %s\n' "$(date -Is)" "$msg" >>"$LOG_FILE" 2>/dev/null || true
  fi
}

# name|file.zst|expected_bytes|md5_of_zst (Dataverse API)|persistentId suffix
dataset_table() {
  # Columns: key  filename  bytes  md5(zst, Dataverse)  doi suffix
  cat <<'EOF'
books       books_200M_uint64.zst        1072930920  cd1f8bcb0dfd36f9ab08d160b887bf8a  A6HDNT
books32     books_200M_uint32.zst         580452341  2f5e8b7931f5240ebe5447edea96d431  5YTV8K
fb          fb_200M_uint64.zst            313994338  fec241e8b021b198b0849fbd5564c05f  EATHF7
osm_cellids osm_cellids_200M_uint64.zst  1205063374  42575cb58f24bb7ea0a623d422d4c9a6  8FX9BV
wiki_ts     wiki_ts_200M_uint64.zst       116483593  6a2b17020959084ce2640177ee4afd5e  SVN8PI
EOF
}

url_for() { # doi-suffix -> Dataverse download URL (303-redirects to signed S3)
  printf 'https://dataverse.harvard.edu/api/access/datafile/:persistentId?persistentId=doi:10.7910/DVN/JGVF9A/%s' "$1"
}

file_size() { stat -c %s "$1" 2>/dev/null || echo 0; }

md5_of() { md5sum "$1" | awk '{print $1}'; }

download_one() {
  local key="$1" fname="$2" expected="$3" md5_expected="$4" suffix="$5"
  local url final part bin
  url="$(url_for "$suffix")"
  final="$DATA_DIR/$fname"
  part="$final.part"
  bin="$DATA_DIR/${fname%.zst}.bin"

  log "dataset=$key file=$fname expected_bytes=$expected md5_zst=$md5_expected url=$url"

  if [ "$DRY_RUN" = "1" ]; then
    echo "DRY-RUN would download: curl -L -C - --fail --retry 5 --retry-all-errors -o $part $url"
    echo "DRY-RUN final=$final bin=$bin"
    return 0
  fi

  mkdir -p "$DATA_DIR"

  # --- skip if the final .zst is already complete and valid -----------------
  if [ -f "$final" ]; then
    local have
    have="$(file_size "$final")"
    if [ "$have" = "$expected" ]; then
      local got
      got="$(md5_of "$final")"
      if [ "$got" = "$md5_expected" ]; then
        log "skip: $final already complete ($have bytes, md5 ok)"
        maybe_decompress "$final" "$bin"
        return 0
      fi
      log "warning: $final has expected size but md5 $got != $md5_expected; re-downloading"
    else
      log "warning: $final has size $have != expected $expected; re-downloading"
    fi
  fi

  # --- resumable download into .part ----------------------------------------
  local part_size=0
  [ -f "$part" ] && part_size="$(file_size "$part")"
  if [ "$part_size" -gt "$expected" ]; then
    echo "error: $part is $part_size bytes, larger than expected $expected; refusing to resume." >&2
    echo "       Inspect/remove $part manually, then re-run." >&2
    return 1
  fi
  if [ "$part_size" = "$expected" ]; then
    log "resume: $part already has all $expected bytes; verifying checksum only"
  else
    log "download: $part starting at byte $part_size of $expected (curl -L -C -)"
    local curl_cmd=(curl -L -C - --fail --retry 5 --retry-delay 5 --retry-all-errors
                    --connect-timeout 30 -o "$part" "$url")
    if [ -x "$RETRY_HELPER" ]; then
      log "wrapping curl with host retry helper: $RETRY_HELPER --max-attempts $RETRY_MAX"
      "$RETRY_HELPER" --max-attempts "$RETRY_MAX" "${curl_cmd[@]}"
    else
      "${curl_cmd[@]}"
    fi
  fi

  # --- verify size + MD5 of the .zst, then promote .part -> final -----------
  local got_size got_md5
  got_size="$(file_size "$part")"
  if [ "$got_size" != "$expected" ]; then
    echo "error: incomplete download: $part is $got_size of $expected bytes;" >&2
    echo "       re-run this script to resume (curl -C -)." >&2
    return 1
  fi
  got_md5="$(md5_of "$part")"
  if [ "$got_md5" != "$md5_expected" ]; then
    echo "error: md5 mismatch for $part: got $got_md5 expected $md5_expected" >&2
    echo "       keeping $part for inspection; not decompressing." >&2
    return 1
  fi
  mv -f "$part" "$final"
  log "verified: $final ($got_size bytes, md5 ok, sha256=$(sha256sum "$final" | awk '{print $1}'))"

  # --- decompress ------------------------------------------------------------
  maybe_decompress "$final" "$bin"
}

maybe_decompress() {
  local src="$1" dst="$2"
  if [ "$DECOMPRESS" != "1" ]; then
    log "decompress skipped (SOSD_DECOMPRESS=$DECOMPRESS): $src"
    return 0
  fi
  if [ -f "$dst" ] && [ "$dst" -nt "$src" ]; then
    log "skip decompress: $dst is newer than $src"
    return 0
  fi
  case "$src" in
    *.zst)
      if ! command -v zstd >/dev/null 2>&1; then
        echo "error: zstd not found in PATH; cannot decompress $src" >&2
        echo "       install zstd (e.g. pacman -S zstd / apt install zstd), or set SOSD_DECOMPRESS=0" >&2
        return 1
      fi
      log "decompress: zstd -dc $src > $dst.tmp"
      zstd -dc "$src" >"$dst.tmp" && mv -f "$dst.tmp" "$dst"
      ;;
    *.gz)
      log "decompress: gzip -dc $src > $dst.tmp"
      gzip -dc "$src" >"$dst.tmp" && mv -f "$dst.tmp" "$dst"
      ;;
    *)
      log "skip decompress: unknown compression for $src (left as-is)"
      return 0
      ;;
  esac
  log "decompressed: $dst ($(file_size "$dst") bytes; SOSD format = 8-byte LE count header + LE keys)"
}

main() {
  if [ $# -ne 1 ]; then
    usage >&2
    exit 2
  fi
  local want="$1"
  case "$want" in
    books|books32|fb|osm_cellids|wiki_ts|all) ;;
    -h|--help) usage; exit 0 ;;
    *) echo "error: unknown dataset '$want'" >&2; usage >&2; exit 2 ;;
  esac

  command -v curl >/dev/null 2>&1 || { echo "error: curl not found" >&2; exit 1; }

  local key fname expected md5 suffix
  while read -r key fname expected md5 suffix; do
    case "$key" in ''|\#*) continue ;; esac
    # `all` = the four pinned datasets only; books32 is fetched only when named.
    if [ "$want" = "$key" ] || { [ "$want" = "all" ] && [ "$key" != "books32" ]; }; then
      download_one "$key" "$fname" "$expected" "$md5" "$suffix"
    fi
  done <<EOF
$(dataset_table)
EOF
  log "done dataset(s)=$want"
}

main "$@"
