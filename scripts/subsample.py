#!/usr/bin/env python3
"""Deterministic power-of-10 subsampling of a sorted SOSD key file.

Input format (default, ``--format auto``):
  SOSD-native binary, as produced by ``scripts/download_sosd.sh`` from the
  decompressed ``.zst`` and as read by upstream SOSD ``util.h:load_data``:

    bytes [0,8)   unsigned 64-bit little-endian element count N_total
    bytes [8,...) N_total little-endian keys (uint64, or uint32), sorted

  A headerless raw little-endian array is also accepted (``--format raw``;
  in ``auto`` mode it is recognised when the file size is a multiple of the
  element size and the 8-byte-header equation does not hold exactly).
  Ambiguity note: a raw file whose first element happens to equal
  ``(filesize-8)/elemsize`` satisfies both equations and is read as header
  format in ``auto`` mode -- pass ``--format raw``/``--format header`` to
  force the interpretation.

Sampling rule (deterministic, no RNG / no seed needed):
  evenly spaced indices  idx_i = floor(i * N_total / N),  i = 0 .. N-1
  for a requested output count N <= N_total. The output is a subsequence of
  the input, so sorted order is preserved (duplicates present in the input
  are kept as-is; this tool does not deduplicate). Evenly spaced sampling
  preserves the full key range, unlike first-N of a sorted file which
  would bias every subsample to the smallest keys. ``N == N_total`` copies
  the keys unchanged (byte copy when the output format matches the input).

Output format (default): SOSD-native again -- an 8-byte little-endian
count header (value N) followed by N little-endian keys. Use
``--raw-output`` for a headerless pure key array instead.

Examples:
  # one size, default output data/derived/books_1000000.bin
  python3 scripts/subsample.py data/raw/books_200M_uint64.bin --count 1000000

  # all powers of ten that fit (1e5, 1e6, 1e7, 1e8) in data/derived/
  python3 scripts/subsample.py data/raw/books_200M_uint64.bin --powers-of-10

  # explicit output path / raw (headerless) output / forced input format
  python3 scripts/subsample.py in.bin --count 100000 --format raw \
      --raw-output --output /tmp/keys.bin

Stdlib only. The input is memory-mapped and read by index; the output is
streamed, so neither file is loaded into RAM wholesale (one dataset at a
time is the intended use).
"""

from __future__ import annotations

import argparse
import mmap
import os
import re
import shutil
import struct
import sys
from array import array

BLOCK_ELEMENTS = 1 << 20  # flush threshold for buffered output elements
POWERS_OF_10 = (100_000, 1_000_000, 10_000_000, 100_000_000)
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"


def eprint(*args: object) -> None:
    print(*args, file=sys.stderr)


def infer_dtype(path: str) -> tuple[str, int, str]:
    """Return (dtype_name, elemsize, struct_code) from the filename if possible."""
    base = os.path.basename(path)
    if "_uint32" in base:
        return "uint32", 4, "I"
    if "_uint64" in base:
        return "uint64", 8, "Q"
    eprint(f"warning: cannot infer dtype from filename {base!r}; assuming uint64 "
           "(pass --dtype uint32 for 32-bit keys)")
    return "uint64", 8, "Q"


def dataset_stem(path: str) -> str:
    """books_200M_uint64.bin -> books ; osm_cellids_200M_uint64.bin -> osm_cellids"""
    base = os.path.basename(path)
    for ext in (".bin", ".zst"):
        if base.endswith(ext):
            base = base[: -len(ext)]
    m = re.match(r"^(.*)_\d+[MKGB]_uint(?:32|64)$", base)
    if m:
        return m.group(1)
    m = re.match(r"^(.*)_uint(?:32|64)$", base)
    if m:
        return m.group(1)
    return base


def detect_layout(path: str, fmt: str, elemsize: int) -> tuple[int, int]:
    """Return (header_bytes, total_elements) for the input file."""
    size = os.path.getsize(path)
    if size < 8:
        raise ValueError(f"input {path!r} is only {size} bytes; not a SOSD key file")
    with open(path, "rb") as f:
        head8 = f.read(8)
    if head8[:4] == ZSTD_MAGIC:
        raise ValueError(
            f"input {path!r} looks zstd-compressed; decompress it first "
            "(scripts/download_sosd.sh does this -> data/raw/<name>.bin)")

    def is_header() -> bool:
        if size < 8 or (size - 8) % elemsize != 0:
            return False
        (count,) = struct.unpack("<Q", head8)
        return count == (size - 8) // elemsize

    if fmt == "header":
        if not is_header():
            raise ValueError(
                "--format header but file size/count do not agree: "
                f"size={size}, first_uint64={struct.unpack('<Q', head8)[0]}")
        return 8, (size - 8) // elemsize
    if fmt == "raw":
        if size % elemsize != 0:
            raise ValueError(f"--format raw but file size {size} is not a multiple of {elemsize}")
        return 0, size // elemsize
    # auto
    if is_header():
        return 8, (size - 8) // elemsize
    if size % elemsize == 0:
        return 0, size // elemsize
    raise ValueError(f"cannot interpret {path!r}: size={size} matches neither "
                     "SOSD header format nor a raw array; pass --format explicitly")


def subsample(inp: str, out: str, count: int, *, dtype: str, elemsize: int,
              code: str, fmt: str, raw_output: bool, verify: bool) -> dict:
    if count <= 0:
        raise ValueError(f"count must be positive, got {count}")
    header_bytes, total = detect_layout(inp, fmt, elemsize)
    if count > total:
        raise ValueError(f"requested count {count} > input elements {total} "
                         f"({inp}); refusing to invent keys")
    if os.path.abspath(inp) == os.path.abspath(out):
        raise ValueError("output path equals input path; refusing to overwrite the source")

    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    input_is_header = header_bytes == 8
    if array(code).itemsize != elemsize:
        raise RuntimeError(f"platform array({code!r}) itemsize {array(code).itemsize} "
                           f"!= element size {elemsize}; refusing to write a wrong-width file")
    # Byte-copy fast path only when input and output layouts are identical
    # (both SOSD-header) and every element is kept.
    fast_copy = count == total and input_is_header and not raw_output

    with open(inp, "rb") as fin, open(out, "wb") as fout:
        if not raw_output:
            fout.write(struct.pack("<Q", count))
        if fast_copy:
            fin.seek(header_bytes)  # skip the input count header (already written)
            shutil.copyfileobj(fin, fout, length=1 << 20)
        else:
            mm = mmap.mmap(fin.fileno(), 0, access=mmap.ACCESS_READ)
            try:
                unpack_from = struct.Struct("<" + code).unpack_from
                buf = array(code)
                base = header_bytes
                for i in range(count):
                    idx = (i * total) // count
                    buf.append(unpack_from(mm, base + idx * elemsize)[0])
                    if len(buf) >= BLOCK_ELEMENTS:
                        buf.tofile(fout)
                        buf = array(code)
                if buf:
                    buf.tofile(fout)
            finally:
                mm.close()

    result = {
        "input": inp,
        "output": out,
        "input_format": "sosd-header" if input_is_header else "raw",
        "output_format": "raw" if raw_output else "sosd-header",
        "dtype": dtype,
        "input_elements": total,
        "output_elements": count,
        "output_bytes": os.path.getsize(out),
    }
    expected_bytes = count * elemsize + (0 if raw_output else 8)
    if result["output_bytes"] != expected_bytes:
        raise RuntimeError(f"internal error: wrote {result['output_bytes']} bytes, "
                           f"expected {expected_bytes}")
    if verify:
        verify_output(out, count, elemsize, code, raw_output)
        result["verified_sorted"] = True
    return result


def verify_output(path: str, count: int, elemsize: int, code: str, raw_output: bool) -> None:
    header_bytes, total = detect_layout(path, "raw" if raw_output else "header", elemsize)
    if total != count:
        raise RuntimeError(f"verify failed: {path} holds {total} elements, expected {count}")
    with open(path, "rb") as f:
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        try:
            unpack_from = struct.Struct("<" + code).unpack_from
            prev = None
            for i in range(total):
                v = unpack_from(mm, header_bytes + i * elemsize)[0]
                if prev is not None and v < prev:
                    raise RuntimeError(f"verify failed: output not sorted at index {i} ({prev} -> {v})")
                prev = v
        finally:
            mm.close()


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("input", help="sorted key file (SOSD .bin from download_sosd.sh, or a raw LE array)")
    grp = p.add_mutually_exclusive_group(required=True)
    grp.add_argument("--count", type=int, help="output element count N (e.g. 1000000)")
    grp.add_argument("--powers-of-10", action="store_true",
                     help="emit 1e5, 1e6, 1e7, 1e8 (those <= input size) to --output-dir")
    p.add_argument("--output", help="explicit output path (single --count mode only)")
    default_outdir = os.path.normpath(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "derived"))
    p.add_argument("--output-dir", default=default_outdir,
                   help="derived directory for default/<dataset>_<N>.bin names (default: <repo>/data/derived)")
    p.add_argument("--dtype", choices=("uint64", "uint32"), default=None,
                   help="element type (default: inferred from filename, else uint64)")
    p.add_argument("--format", choices=("auto", "header", "raw"), default="auto",
                   help="input layout (default: auto-detect, header preferred on exact match)")
    p.add_argument("--raw-output", action="store_true",
                   help="write a headerless raw array instead of the SOSD count-header format")
    p.add_argument("--verify", action="store_true",
                   help="re-read each output and check element count + non-decreasing order")
    args = p.parse_args(argv)

    if args.output and args.powers_of_10:
        p.error("--output cannot be combined with --powers-of-10")

    if args.dtype == "uint32":
        dtype, elemsize, code = "uint32", 4, "I"
    elif args.dtype == "uint64":
        dtype, elemsize, code = "uint64", 8, "Q"
    else:
        dtype, elemsize, code = infer_dtype(args.input)

    try:
        header_bytes, total = detect_layout(args.input, args.format, elemsize)
        counts = [args.count] if args.count is not None else [n for n in POWERS_OF_10 if n <= total]
        if args.powers_of_10 and not counts:
            eprint(f"error: input has only {total} elements; no power of ten (1e5..1e8) fits")
            return 1
        if args.powers_of_10:
            skipped = [n for n in POWERS_OF_10 if n > total]
            if skipped:
                eprint(f"note: skipping {skipped} (larger than input element count {total})")
        stem = dataset_stem(args.input)
        for n in counts:
            if args.output:
                out = args.output
            else:
                out = os.path.join(args.output_dir, f"{stem}_{n}.bin")
            r = subsample(args.input, out, n, dtype=dtype, elemsize=elemsize, code=code,
                          fmt=args.format, raw_output=args.raw_output, verify=args.verify)
            print(f"input={r['input']} format={r['input_format']} dtype={r['dtype']} "
                  f"total={r['input_elements']}")
            print(f"indices: floor(i*total/N), i=0..{n - 1} (evenly spaced, deterministic)")
            print(f"output={r['output']} format={r['output_format']} elements={r['output_elements']} "
                  f"bytes={r['output_bytes']}" + (" verified_sorted=True" if args.verify else ""))
    except (ValueError, RuntimeError, OSError) as exc:
        eprint(f"error: {exc}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
