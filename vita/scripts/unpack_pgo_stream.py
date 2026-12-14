#!/usr/bin/env python3
"""
unpack_pgo_stream.py - Unpack vita_pgo_rt.cpp's pgo.gcda.stream into .gcda files.

Matches GCC 15 libgcov's __gcov_filename_to_gcfn + __gcov_info_to_gcda stream format:
  [uint32 GCOV_FILENAME_MAGIC (0x6763666E)]
  [uint32 version]
  [uint32 name_len (includes trailing NUL)]
  [char   name[name_len]]
  [uint32 GCOV_DATA_MAGIC (0x67636461)]
  [uint32 version]
  [uint32 stamp]
  [uint32 checksum]
  [records: uint32 tag, int32 length_bytes (if tag != 0); if length_bytes > 0: length_bytes payload]
  ... terminated by uint32 tag == 0 (end-of-file marker, included in each .gcda)

By default, relative '/' separators are mangled to '#' (e.g. CMakeFiles#infected.dir#src#app_main.cpp.gcda)
so GCC -fprofile-use=<out_dir> -fprofile-prefix-path=<build_dir> finds them directly.
Pass --nested to write nested subdirectories instead.
"""

from __future__ import annotations

import argparse
import struct
import sys
import tempfile
from pathlib import Path
from typing import List, Optional, Sequence, Tuple

GCOV_FILENAME_MAGIC = 0x6763666E  # "gcfn"
GCOV_DATA_MAGIC = 0x67636461      # "gcda"
U32_LE = struct.Struct("<I")
I32_LE = struct.Struct("<i")
GCFN_HDR = struct.Struct("<3I")
GCDA_HDR = struct.Struct("<4I")


def _sanitize_rel_path(raw_name: str, strip_prefixes: Sequence[str]) -> Path:
    norm = raw_name.replace("\\", "/")
    for pref in strip_prefixes:
        p = pref.replace("\\", "/").rstrip("/")
        if p and norm.startswith(p + "/"):
            norm = norm[len(p) + 1 :]
            break
    parts: List[str] = []
    for part in norm.split("/"):
        if not part or part == ".":
            continue
        if part == "..":
            raise ValueError(f"unsafe '..' component in stream filename: {raw_name!r}")
        parts.append(part)
    if not parts:
        raise ValueError(f"empty stream filename: {raw_name!r}")
    return Path(*parts)


def _target_path(out_dir: Path, raw_name: str, strip_prefixes: Sequence[str], nested: bool) -> Path:
    norm = raw_name.replace("\\", "/")
    for pref in strip_prefixes:
        p = pref.replace("\\", "/").rstrip("/")
        if p and norm.startswith(p + "/"):
            norm = norm[len(p) + 1 :]
            break
    rel = _sanitize_rel_path(norm, ())
    if nested:
        return out_dir / rel
    # Preserve leading '/' as '#' if an unstripped absolute path remains, matching GCC gcov mangling.
    had_leading_slash = norm.startswith("/")
    mangled = ("#" if had_leading_slash else "") + "#".join(rel.parts)
    return out_dir / mangled


def parse_pgo_stream(data: bytes) -> List[Tuple[str, bytes]]:
    """Parse concatenated gcfn + gcda unit records from a pgo.gcda.stream buffer."""
    units: List[Tuple[str, bytes]] = []
    pos = 0
    total = len(data)
    while pos < total:
        if pos + GCFN_HDR.size > total:
            raise ValueError(f"truncated gcfn header at offset {pos:#x}")
        magic, fn_ver, name_len = GCFN_HDR.unpack_from(data, pos)
        if magic != GCOV_FILENAME_MAGIC:
            raise ValueError(f"expected GCOV_FILENAME_MAGIC (0x{GCOV_FILENAME_MAGIC:08x}) at offset {pos:#x}, got 0x{magic:08x}")
        pos += GCFN_HDR.size
        if name_len == 0 or pos + name_len > total:
            raise ValueError(f"invalid filename length {name_len} at offset {pos:#x}")
        raw_name_bytes = data[pos : pos + name_len]
        pos += name_len
        raw_name = raw_name_bytes.rstrip(b"\x00").decode("utf-8", errors="replace")

        gcda_start = pos
        if pos + GCDA_HDR.size > total:
            raise ValueError(f"truncated gcda header for {raw_name!r} at offset {pos:#x}")
        d_magic, d_ver, _stamp, _chk = GCDA_HDR.unpack_from(data, pos)
        if d_magic != GCOV_DATA_MAGIC:
            raise ValueError(f"expected GCOV_DATA_MAGIC (0x{GCOV_DATA_MAGIC:08x}) for {raw_name!r} at offset {pos:#x}, got 0x{d_magic:08x}")
        if d_ver != fn_ver:
            raise ValueError(f"version mismatch for {raw_name!r}: gcfn=0x{fn_ver:08x} gcda=0x{d_ver:08x}")
        pos += GCDA_HDR.size

        # Walk records until explicit EOF tag (0) or next GCOV_FILENAME_MAGIC / EOF.
        while pos < total:
            if pos + 4 > total:
                raise ValueError(f"truncated record tag for {raw_name!r} at offset {pos:#x}")
            (tag,) = U32_LE.unpack_from(data, pos)
            if tag == GCOV_FILENAME_MAGIC:
                break
            pos += 4
            if tag == 0:
                break
            if pos + 4 > total:
                raise ValueError(f"truncated record length for {raw_name!r} tag=0x{tag:08x} at offset {pos:#x}")
            (length_bytes,) = I32_LE.unpack_from(data, pos)
            pos += 4
            if length_bytes > 0:
                if pos + length_bytes > total:
                    raise ValueError(
                        f"truncated record payload ({length_bytes} bytes) for {raw_name!r} tag=0x{tag:08x} at offset {pos:#x}"
                    )
                pos += length_bytes

        units.append((raw_name, data[gcda_start:pos]))
    return units


def unpack_stream(
    stream_path: Path,
    out_dir: Path,
    strip_prefixes: Sequence[str] = (),
    nested: bool = False,
    verbose: bool = False,
) -> Tuple[int, int]:
    data = stream_path.read_bytes()
    units = parse_pgo_stream(data)
    out_dir.mkdir(parents=True, exist_ok=True)
    total_bytes = 0
    for raw_name, gcda_bytes in units:
        dst = _target_path(out_dir, raw_name, strip_prefixes, nested)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(gcda_bytes)
        total_bytes += len(gcda_bytes)
        if verbose:
            print(f"  {dst.relative_to(out_dir)} ({len(gcda_bytes)} bytes)")
    return len(units), total_bytes


def _build_test_gcda(version: int, stamp: int, checksum: int, records: Sequence[Tuple[int, int, bytes]]) -> bytes:
    out = bytearray(GCDA_HDR.pack(GCOV_DATA_MAGIC, version, stamp, checksum))
    for tag, length_bytes, payload in records:
        out += U32_LE.pack(tag)
        out += I32_LE.pack(length_bytes)
        out += payload
    out += U32_LE.pack(0)  # EOF tag
    return bytes(out)


def run_selftest() -> int:
    ver = 0x4235322A  # 'B52*'
    gcda1 = _build_test_gcda(
        ver,
        0x11223344,
        0xAABBCCDD,
        [
            (0x01000000, 12, struct.pack("<3I", 1, 0x10, 0x20)),
            (0x01A10000, 16, struct.pack("<2q", 42, 7)),
        ],
    )
    gcda2 = _build_test_gcda(
        ver,
        0x55667788,
        0x12345678,
        [
            (0x01000000, 0, b""),       # empty function record
            (0x01000000, 12, struct.pack("<3I", 2, 0x30, 0x40)),
            (0x01A10000, -24, b""),     # negative length: all-zero counters compact encoding
        ],
    )

    def gcfn(name: str) -> bytes:
        nb = name.encode("utf-8") + b"\x00"
        return GCFN_HDR.pack(GCOV_FILENAME_MAGIC, ver, len(nb)) + nb

    stream_bytes = (
        gcfn("CMakeFiles/infected.dir/src/app_main.cpp.gcda")
        + gcda1
        + gcfn("/tmp/extra_build/lean_000.gcda")
        + gcda2
    )

    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        stream_file = root / "pgo.gcda.stream"
        stream_file.write_bytes(stream_bytes)

        flat_dir = root / "flat"
        n_flat, b_flat = unpack_stream(stream_file, flat_dir, strip_prefixes=["/tmp/extra_build"], nested=False)
        assert n_flat == 2, f"expected 2 files, got {n_flat}"
        assert b_flat == len(gcda1) + len(gcda2), f"byte mismatch: {b_flat}"
        p1 = flat_dir / "CMakeFiles#infected.dir#src#app_main.cpp.gcda"
        p2 = flat_dir / "lean_000.gcda"
        assert p1.read_bytes() == gcda1, "gcda1 content mismatch in flat mode"
        assert p2.read_bytes() == gcda2, "gcda2 content mismatch in flat mode"

        nest_dir = root / "nested"
        n_nest, b_nest = unpack_stream(stream_file, nest_dir, strip_prefixes=["/tmp/extra_build"], nested=True)
        assert n_nest == 2 and b_nest == len(gcda1) + len(gcda2)
        assert (nest_dir / "CMakeFiles/infected.dir/src/app_main.cpp.gcda").read_bytes() == gcda1
        assert (nest_dir / "lean_000.gcda").read_bytes() == gcda2

    print("unpack_pgo_stream --selftest: PASS (2 units, flat + nested + negative-length zero-counter records)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Unpack vita_pgo_rt.cpp pgo.gcda.stream into .gcda files")
    ap.add_argument("stream", nargs="?", type=Path, help="Input pgo.gcda.stream path")
    ap.add_argument("out_dir", nargs="?", type=Path, help="Output .gcda directory")
    ap.add_argument("--strip-prefix", action="append", default=[], help="Optional extra path prefix to strip before mangling")
    ap.add_argument("--nested", action="store_true", help="Write nested subdirectories instead of GCC '#' mangled filenames")
    ap.add_argument("-v", "--verbose", action="store_true", help="List each unpacked .gcda file")
    ap.add_argument("--selftest", action="store_true", help="Run built-in binary stream parser self-test and exit")
    args = ap.parse_args(argv)

    if args.selftest:
        return run_selftest()
    if args.stream is None or args.out_dir is None:
        ap.error("stream and out_dir are required (or pass --selftest)")

    count, total_bytes = unpack_stream(
        args.stream,
        args.out_dir,
        strip_prefixes=args.strip_prefix,
        nested=args.nested,
        verbose=args.verbose,
    )
    print(f"unpack_pgo_stream: unpacked {count} .gcda files ({total_bytes} bytes total) into {args.out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
