# SOSD provenance — sources, probes, downloads, formats

Status of this file: **final** — `books` and `wiki_ts` were downloaded,
verified, and decompressed on this host (§5); `fb` and `osm_cellids` were
probed live (§2) but not downloaded in this session (one dataset at a time;
run `./scripts/download_sosd.sh fb` / `osm_cellids` to fetch them). Every
size/hash below is either copied from the Harvard Dataverse API response, a
live HTTP `Content-Range` header, or a local `stat`/`md5sum`/`sha256sum` run —
nothing is estimated or recalled from memory.

- Date (host clock at probe time): 2026-12-14, +02:00 (`date -Is` → `2026-12-14T04:45:46+02:00`)
- Host: `mobilis`; disk `/home/sifr` 476G total / 136G free at start; RAM 15Gi
  (5.6Gi used, 1.7Gi free, 9.1Gi buff/cache) — one dataset at a time, streamed.
- Tools: `curl 8.23.0`, `zstd 1.6.0` (`/usr/bin/zstd`, `/usr/bin/unzstd` present),
  `python3 3.14.10`, `md5sum`/`sha256sum`/`stat` present, `shellcheck` present.
- Pre-existing cache search (bounded): `find /home/sifr -maxdepth 4` for
  `*books*`, `*osm_cellids*`, `*wiki_ts*`, `*sosd*`, `*fb_200m*` found **no**
  cached SOSD dataset (only unrelated `sifr-dev/...books...` files).

## 1. Pinned source and exact file list (Harvard Dataverse)

Pinned by the main agent: Harvard Dataverse **doi:10.7910/DVN/JGVF9A**.
Dataset listing API (HTTP 200, 7058 bytes JSON at probe time):

```
GET https://dataverse.harvard.edu/api/datasets/:persistentId/?persistentId=doi:10.7910/DVN/JGVF9A
→ status OK, latestVersion version 10.0 RELEASED (id 196776, released 2020-06-04)
```

Files listed by that API (id / filename / filesize / MD5 of the `.zst` /
persistentId). The MD5s are Dataverse's checksums **of the compressed `.zst`
files**, not of the decompressed data:

| key in `download_sosd.sh` | file | Dataverse file id | `.zst` bytes (API `filesize`) | MD5 (`.zst`, API) | persistentId |
|---|---|---|---|---|---|
| `books` | `books_200M_uint64.zst` | 3821002 | 1072930920 | `cd1f8bcb0dfd36f9ab08d160b887bf8a` | `doi:10.7910/DVN/JGVF9A/A6HDNT` |
| `books32` (extra) | `books_200M_uint32.zst` | 3811099 | 580452341 | `2f5e8b7931f5240ebe5447edea96d431` | `doi:10.7910/DVN/JGVF9A/5YTV8K` |
| `fb` | `fb_200M_uint64.zst` | 3811100 | 313994338 | `fec241e8b021b198b0849fbd5564c05f` | `doi:10.7910/DVN/JGVF9A/EATHF7` |
| `osm_cellids` | `osm_cellids_200M_uint64.zst` | 3821004 | 1205063374 | `42575cb58f24bb7ea0a623d422d4c9a6` | `doi:10.7910/DVN/JGVF9A/8FX9BV` |
| `wiki_ts` | `wiki_ts_200M_uint64.zst` | 3860043 | 116483593 | `6a2b17020959084ce2640177ee4afd5e` | `doi:10.7910/DVN/JGVF9A/SVN8PI` |

Download URL pattern for each (one `303` redirect to a pre-signed
`dvn-cloud-iqss.s3.amazonaws.com/...` URL, `X-Amz-Expires=3600`):

```
https://dataverse.harvard.edu/api/access/datafile/:persistentId?persistentId=doi:10.7910/DVN/JGVF9A/<SUFFIX>
```

with `<SUFFIX>` ∈ {`A6HDNT`, `5YTV8K`, `EATHF7`, `8FX9BV`, `SVN8PI`} per the table.

## 2. Live probes of every download URL (2026-12-14, this host)

Method, because plain `curl -I -L` is misleading here: Dataverse answers the
API URL with `303` to a pre-signed S3 URL. A **HEAD** on that signed URL
returns **403 Forbidden** (`application/xml`) for all five files, while a
**Range GET `bytes=0-0`** returns **`206 Partial Content`** with
`Accept-Ranges: bytes` and a `Content-Range: bytes 0-0/<TOTAL>` whose total
exactly matches the API `filesize` above. Range/resume therefore works; HEAD
does not. (This is why `scripts/download_sosd.sh` uses GET with `curl -L -C -`,
never HEAD, to validate/resume.)

| file | HEAD (-L) result | Range GET `0-0` result | `Content-Range` total |
|---|---|---|---|
| `books_200M_uint32.zst` (5YTV8K) | 403 (after 1 redirect) | 206, 1 byte | 580452341 |
| `books_200M_uint64.zst` (A6HDNT) | 403 (after 1 redirect) | 206, 1 byte | 1072930920 |
| `fb_200M_uint64.zst` (EATHF7) | 403 (after 1 redirect) | 206, 1 byte | 313994338 |
| `osm_cellids_200M_uint64.zst` (8FX9BV) | 403 (after 1 redirect) | 206, 1 byte | 1205063374 |
| `wiki_ts_200M_uint64.zst` (SVN8PI) | 403 (after 1 redirect) | 206, 1 byte | 116483593 |

`Content-Disposition` on the 206 responses names the expected `.zst` filename
in every case (e.g. `attachment; filename*=UTF-8''books_200M_uint64.zst`).

### URLs tried and rejected (recorded so they are not retried blindly)

| candidate | result |
|---|---|
| `https://dataverse.harvard.edu/api/datasets/:persistentId/?persistentId=doi:10.7910/DVN/NPOSEI` | HTTP 404, JSON body, `content-length: 127` — that DOI guess is not this dataset |
| `https://dataverse.harvard.edu/dataset.xhtml?persistentId=doi:10.7910/DVN/NPOSEI` | HTTP 202, `content-length: 0` (bot/queue page, no file list) |
| `https://sosd-data.s3.amazonaws.com/books_200M_uint64.zst` | HTTP 404 `application/xml` — no such public bucket/object found |
| `https://sosd-data.s3.amazonaws.com/books_800M_uint64.zst` | curl exit 35 (SSL connect error), http_code `000` — no usable object |
| Dropbox `https://www.dropbox.com/s/y2u3nbanbnbmg7n/books_800M_uint64.zst?dl=1` (upstream SOSD `scripts/download.sh`) | HEAD (-L): final HTTP 200, `content-length: 4094295332`, `accept-ranges: bytes`, 3 redirects — real, but it is the **800M** variant, not the pinned 200M Dataverse file |
| Dropbox `https://www.dropbox.com/s/j1d4ufn4fyb4po2/osm_cellids_800M_uint64.zst?dl=1` (upstream) | HEAD (-L): final HTTP 200, `content-length: 3668280263`, `accept-ranges: bytes`, 3 redirects — real 800M variant, not pinned |

Upstream reference (for cross-checking decompressed checksums):
`learnedsystems/SOSD/scripts/download.sh` downloads the same Dataverse
persistentIds for `wiki_ts_200M_uint64` (`SVN8PI`), `books_200M_uint32`
(`5YTV8K`) and `fb_200M_uint64` (`EATHF7`), plus the two Dropbox 800M files
above. Its hard-coded MD5s are of the **decompressed** files (it checksums
after `zstd -d`), unlike the Dataverse MD5s in §1: wiki_ts
`4f1402b1c476d67f77d2da4955432f7d`, books_200M_uint32
`9f3e578671e5c0348cdddc9c68946770`, fb_200M_uint64
`3b0f820caa0d62150e87ce94ec989978`, books_800M_uint64
`8708eb3e1757640ba18dcd3a0dbb53bc`, osm_cellids_800M_uint64
`70670bf41196b9591e07d0128a281b9a`. There is no upstream-published MD5 for
`books_200M_uint64` / `osm_cellids_200M_uint64` decompressed; locally computed
hashes in §5 are labelled as such.

## 3. On-disk format of the decompressed data (verified, not assumed)

Upstream SOSD `util.h` (`load_data`/`write_data`, learnedsystems/SOSD master)
reads/writes: an **8-byte little-endian uint64 element count**, followed by
that many little-endian keys (`uint32` or `uint64` by filename suffix). So a
decompressed SOSD file is **not** a pure key array:

```
bytes [0,8)   uint64 LE count N
bytes [8,...) N keys, LE, sorted (uint64 unless the name says uint32)
```

Expected decompressed sizes at N=200,000,000: uint64 → `8 + 200000000*8 =
1600000008` bytes; uint32 → `8 + 200000000*4 = 800000008` bytes. The locally
downloaded files are checked against both the size formula and the header
count in §5.

Consequences for this repo's scripts:

- `scripts/download_sosd.sh` decompresses to `data/raw/<name>.bin`
  **preserving** the SOSD-native header (it does not strip it).
- `scripts/subsample.py` defaults to that header format in and out, and also
  accepts/emits headerless raw arrays via `--format raw` / `--raw-output`
  (auto-detection rule and its one ambiguity are documented in the script).

## 4. Scripts (owned files, usage)

### `scripts/download_sosd.sh`

```bash
./scripts/download_sosd.sh books         # books_200M_uint64.zst   -> data/raw/books_200M_uint64.bin
./scripts/download_sosd.sh fb            # fb_200M_uint64.zst      -> data/raw/fb_200M_uint64.bin
./scripts/download_sosd.sh osm_cellids   # osm_cellids_200M_uint64.zst
./scripts/download_sosd.sh wiki_ts       # wiki_ts_200M_uint64.zst
./scripts/download_sosd.sh books32       # extra: books_200M_uint32.zst (upstream's books variant)
./scripts/download_sosd.sh all           # the four pinned datasets (not books32), sequentially, one at a time
```

Behaviour: `curl -L -C - --fail --retry 5 --retry-all-errors` into
`data/raw/<name>.zst.part` (resumable across runs; Dataverse/S3 honours
`Range`, §2), wrapped in the host retry helper **if present**
(`/home/sifr/.config/opencode/bin/retry --max-attempts ${SOSD_RETRY_MAX_ATTEMPTS:-5}`).
On completion the `.part` is promoted to `<name>.zst` only after exact size +
Dataverse MD5 (§1) verification; its SHA256 is logged to
`data/raw/SOSD_DOWNLOAD_LOG.txt`. An already-complete valid `.zst` is skipped.
Decompression (`zstd -dc`, `.gz` falls back to `gzip`) writes
`data/raw/<name>.bin` via a `.tmp` + rename; `SOSD_DECOMPRESS=0` skips it,
`SOSD_DRY_RUN=1` prints the plan without network, `SOSD_DATA_DIR` relocates
the cache. `bash -n` and `shellcheck -S warning` clean at write time.

### `scripts/subsample.py`

```bash
python3 scripts/subsample.py data/raw/books_200M_uint64.bin --count 1000000
#   -> data/derived/books_1000000.bin
python3 scripts/subsample.py data/raw/books_200M_uint64.bin --powers-of-10
#   -> data/derived/books_{100000,1000000,10000000,100000000}.bin (those that fit)
```

Rule (deterministic, no seed/RNG): evenly spaced indices
`idx_i = floor(i * N_total / N)`, `i = 0..N-1` — range-preserving, sorted
order kept, duplicates in the input kept (no deduplication). First-N was
rejected: on sorted data it would keep only the smallest keys. Output keeps
the SOSD 8-byte count header unless `--raw-output`. Stdlib-only, mmap +
streamed output (no whole-file RAM load). Verified on synthetic files before
any real use: exact `floor` indices reproduced, counts/sortedness checked
with `--verify`, raw↔header conversions checked, `N > total` refused,
`N == total` header-format copy byte-identical (`cmp` clean).

## 5. Local download result (this host, 2026-12-14)

Executed via `./scripts/download_sosd.sh books` then
`./scripts/download_sosd.sh wiki_ts` (sequentially, one at a time). Raw cache
is git-ignored (`data/*` except `data/.gitkeep`); the script's own run log is
`data/raw/SOSD_DOWNLOAD_LOG.txt`.

### books — `books_200M_uint64` (pinned default), COMPLETE

- Wall time 20m34.896s at ≈0.87 MB/s from the signed S3 URL (curl progress
  showed ~0.99–1.12 MB/s instantaneous in later samples; the elapsed figure
  includes connection setup). Exit 0.
- Mid-run `.part` snapshot at 04:59:35+02:00: 472M on disk
  (`stat` minutes later: `books_200M_uint64.zst.part 521539584 bytes`) —
  i.e. resume state was real and would have been reused by `-C -`.
- Final files (exact `stat`):
  - `data/raw/books_200M_uint64.zst` — **1072930920 bytes**
    - MD5 `cd1f8bcb0dfd36f9ab08d160b887bf8a` — **equals Dataverse API MD5 (§1)**
    - SHA256 `a7df7c9bff1e0e64a7c458f03ee0996f31120e03cab50a00603deca5a1fd576e`
      (also logged by the script at verification time, 05:08:48+02:00)
  - `data/raw/books_200M_uint64.bin` — **1600000008 bytes**
    (= 8 + 200000000×8; header count read back = **200000000** ✓)
    - MD5 `aeedc7be338399ced89d0bb82287e024` — locally computed; no
      upstream-published decompressed MD5 exists for this file (§2)
    - SHA256 `c71eb78eebb746f0e525e47d3d7e6b097f680c45cf17f1ead1d1f22a8950f939`
    - Full chunked scan: sorted ✓, **0 adjacent duplicate pairs** (unique),
      first key 0, last key 9223372036854784874.
- Skip path re-tested: re-running `./scripts/download_sosd.sh books` exits 0
  in ~1.2s with `skip: ... already complete (... md5 ok)` and
  `skip decompress: ... .bin is newer than ... .zst` — no re-download.

### wiki_ts — `wiki_ts_200M_uint64`, COMPLETE (second end-to-end dataset)

- Wall time 2m8.094s, exit 0. One transient at the very start
  (`curl: (35) Recv failure: Connection reset by peer`) was recovered
  automatically by curl's `--retry-all-errors` — evidence the retry wiring
  works on this host's flaky network; no `.part` loss.
- `data/raw/wiki_ts_200M_uint64.zst` — **116483593 bytes**
  - MD5 `6a2b17020959084ce2640177ee4afd5e` — **equals Dataverse API MD5 (§1)**
  - SHA256 `47bab046b0eb739388f4818711de6437fe99566d32ffde24a7b2d27e79094aa2`
- `data/raw/wiki_ts_200M_uint64.bin` — **1600000008 bytes** (header = 200000000 ✓)
  - MD5 `4f1402b1c476d67f77d2da4955432f7d` — **exactly equals upstream SOSD
    `scripts/download.sh`'s published decompressed MD5 for this file (§2)**.
    This independently confirms file identity, zstd decompression, and the
    §3 header-format reading.
  - SHA256 `097f218d6fc55d93ac3b5bdafc6f35bb34f027972334e929faea3da8198ea34d`
  - Full chunked scan: sorted ✓, first key 979672113, last key 1216240436,
    **109562976 adjacent duplicate pairs** (timestamps repeat heavily — so
    `wiki_ts` subsamples legitimately contain duplicate keys; the subsampler
    preserves them by design, §4).

### Real subsamples generated from the downloaded books/wiki_ts files

`scripts/subsample.py` (evenly spaced `floor(i·total/N)`, `--verify` passed
for each: header count, exact byte size, non-decreasing order):

| output | elements | bytes |
|---|---|---|
| `data/derived/books_100000.bin` | 100000 | 800008 |
| `data/derived/books_1000000.bin` | 1000000 | 8000008 |
| `data/derived/books_10000000.bin` | 10000000 | 80000008 |
| `data/derived/wiki_ts_1000000.bin` | 1000000 | 8000008 |

No 1e8 subsample was generated in this session (the path is synthetic-tested
in §4 and is a single `--count 100000000` run away; it produces an
800000008-byte file under `data/derived/`).

### Not downloaded in this session

`fb` and `osm_cellids`: **downloaded, verified, and decompressed** after
the first draft of this file (main-agent runs of the same script):

- `fb_200M_uint64.zst`: 313,994,338 B, `.zst` SHA-256
  `cbff2be264ad89bdbbda455a62882d3de3bb2a29dfd01ad5e661c134696c9036`;
  decompressed `.bin` 1,600,000,008 B, SHA-256
  `22d5fd6f608e528c2ab60b77d4592efa5765516b75a75350f564feb85d573415`;
  200,000,000 unique sorted keys (correctness harness, `n=200000000`).
- `osm_cellids_200M_uint64.zst`: 1,205,063,374 B (MD5
  `42575cb58f24bb7ea0a623d422d4c9a6` per Dataverse, verified by the
  download script), `.zst` SHA-256
  `06c42a0aa1ea45eb53914560b50833f5f1cb2852f28b4fce05e9a704912b610b`;
  decompressed `.bin` 1,600,000,008 B, SHA-256
  `1d1f5681cbfcd3774de112533dccc4065b58b74adf09684e9ad47298d1caa9e0`;
  200,000,000 unique sorted keys (correctness harness, `n=200000000`).

All four pinned datasets (books, fb, osm_cellids, wiki_ts) are therefore
present under `data/raw/` (git-ignored), each MD5/SHA-256 verified against
the Harvard Dataverse listing for doi:10.7910/DVN/JGVF9A.

## 6. Fallbacks / if the pinned source fails later

1. Re-run `./scripts/download_sosd.sh <dataset>` — it resumes from `.part`
   (`curl -C -`) and re-resolves a fresh signed S3 URL each attempt (the
   3600 s signature expiry therefore does not break long/resumed downloads).
2. Dropbox 800M variants (§2) are live fallbacks for `books`/`osm_cellids`
   only, at 800M keys — a different scale than the pinned 200M files; using
   them would change every N in the experiments and must be re-pinned
   explicitly, not silently substituted.
3. `books32` (Dataverse `5YTV8K`, 580452341 B) is the upstream-SOSD books
   variant if uint32 keys are ever wanted; it is not interchangeable with
   the pinned uint64 `books`.
