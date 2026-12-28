#!/usr/bin/env python3
"""Packs a vitaGL shader_cache/ directory (v3/{v,f}/XX/<16-hex-hash>.gxp) into a single
in-memory binary pack (shaders.vgxpack) matching vitaGL's VGXPACK1 reader (custom_shaders.c).

Binary format (little-endian):
  Header (16 bytes):
    0..8   char[8]   magic = "VGXPACK1"
    8..12  uint32_t  count (N)
    12..16 uint32_t  data_start (16 + N * 24, 16-byte aligned)

  Index table (N * 24 bytes, sorted strictly ascending by (kind, hash)):
    +0   uint64_t  hash   (XXH3_64bits of raw GLSL source, parsed from <16-hex>.gxp)
    +8   uint32_t  kind   (0 = vertex 'v', 1 = fragment 'f')
    +12  uint32_t  offset (4-byte aligned file offset >= data_start)
    +16  uint32_t  size   (byte length of raw .gxp payload)
    +20  uint32_t  pad    (0)

  Payload region (starting at data_start):
    Raw .gxp binaries, each padded with 0x00 to a 4-byte boundary.

Usage:
  pack_shaders.py SRC_DIR OUT_FILE
  pack_shaders.py --verify PACK_FILE [SRC_DIR]
  pack_shaders.py --list PACK_FILE
  pack_shaders.py --selftest
"""

from __future__ import annotations

import argparse
import bisect
import os
import re
import struct
import sys
import tempfile
from pathlib import Path

MAGIC = b"VGXPACK1"
HEADER_FMT = "<8sII"
HEADER_SIZE = struct.calcsize(HEADER_FMT)  # 16
ENTRY_FMT = "<QIIII"
ENTRY_SIZE = struct.calcsize(ENTRY_FMT)    # 24
HEX16_RE = re.compile(r"^[0-9a-fA-F]{16}$")


def align4(n: int) -> int:
    return (n + 3) & ~3


def align16(n: int) -> int:
    return (n + 15) & ~15


def parse_gxp_identity(rel_posix: str) -> tuple[int, int] | None:
    """Extract (kind, hash64) from a vitaGL cache path like v3/f/ab/0123456789ABCDEF.gxp."""
    parts = rel_posix.split("/")
    if not parts or not parts[-1].lower().endswith(".gxp"):
        return None
    stem = parts[-1][:-4]
    if not HEX16_RE.match(stem):
        return None
    kind: int | None = None
    for p in reversed(parts[:-1]):
        if p == "v":
            kind = 0
            break
        if p == "f":
            kind = 1
            break
    if kind is None:
        return None
    return kind, int(stem, 16)


def collect_shaders(src_dir: Path) -> list[tuple[int, int, str, bytes]]:
    if not src_dir.is_dir():
        raise FileNotFoundError(f"shader cache directory not found: {src_dir}")
    by_key: dict[tuple[int, int], tuple[str, bytes]] = {}
    for root, _, files in os.walk(src_dir):
        for fname in files:
            if not fname.lower().endswith(".gxp"):
                continue
            full = Path(root) / fname
            rel = full.relative_to(src_dir).as_posix()
            ident = parse_gxp_identity(rel)
            if ident is None:
                continue
            payload = full.read_bytes()
            if not payload:
                continue
            by_key[ident] = (rel, payload)
    items = [(k[0], k[1], rel, data) for k, (rel, data) in by_key.items()]
    items.sort(key=lambda x: (x[0], x[1]))
    return items


def build_pack_bytes(rel_payloads: list[tuple[str, bytes]]) -> bytes:
    """Build a VGXPACK1 byte buffer from [(rel_path, payload), ...] pairs."""
    by_key: dict[tuple[int, int], bytes] = {}
    for rel, data in rel_payloads:
        ident = parse_gxp_identity(rel)
        if ident is None or not data:
            continue
        by_key[ident] = data
    items = sorted(((k[0], k[1], data) for k, data in by_key.items()), key=lambda x: (x[0], x[1]))
    count = len(items)
    data_start = align16(HEADER_SIZE + count * ENTRY_SIZE)
    table_pad = data_start - (HEADER_SIZE + count * ENTRY_SIZE)

    parts: list[bytes] = [struct.pack(HEADER_FMT, MAGIC, count, data_start)]
    payloads: list[bytes] = []
    cur = data_start
    for kind, h64, data in items:
        parts.append(struct.pack(ENTRY_FMT, h64, kind, cur, len(data), 0))
        payloads.append(data)
        pad = align4(len(data)) - len(data)
        if pad:
            payloads.append(b"\x00" * pad)
        cur += len(data) + pad
    if table_pad:
        parts.append(b"\x00" * table_pad)
    parts.extend(payloads)
    return b"".join(parts)


def pack_shaders(src_dir: Path, out_file: Path) -> int:
    items = collect_shaders(src_dir)
    blob = build_pack_bytes([(rel, data) for _k, _h, rel, data in items])
    out_file.parent.mkdir(parents=True, exist_ok=True)
    tmp = out_file.with_suffix(out_file.suffix + ".tmp")
    tmp.write_bytes(blob)
    os.replace(tmp, out_file)
    return len(items)


def load_pack(pack_file: Path) -> list[tuple[int, int, bytes]]:
    raw = pack_file.read_bytes()
    if len(raw) < HEADER_SIZE:
        raise ValueError(f"{pack_file}: truncated header ({len(raw)} bytes)")
    magic, count, data_start = struct.unpack_from(HEADER_FMT, raw, 0)
    if magic != MAGIC:
        raise ValueError(f"{pack_file}: bad magic {magic!r}, expected {MAGIC!r}")
    if count > (len(raw) - HEADER_SIZE) // ENTRY_SIZE:
        raise ValueError(f"{pack_file}: count {count} exceeds file bounds")
    if HEADER_SIZE + count * ENTRY_SIZE > data_start or data_start > len(raw):
        raise ValueError(f"{pack_file}: invalid data_start {data_start} for count {count}")

    out: list[tuple[int, int, bytes]] = []
    prev_key: tuple[int, int] | None = None
    for i in range(count):
        h64, kind, off, sz, _pad = struct.unpack_from(ENTRY_FMT, raw, HEADER_SIZE + i * ENTRY_SIZE)
        if kind > 1:
            raise ValueError(f"{pack_file}: entry {i} invalid kind {kind}")
        if off < data_start or sz > len(raw) or off > len(raw) - sz:
            raise ValueError(f"{pack_file}: entry {i} payload out of bounds ({off}+{sz} > {len(raw)})")
        key = (kind, h64)
        if prev_key is not None and key <= prev_key:
            raise ValueError(f"{pack_file}: entry {i} out of strict (kind, hash) order")
        prev_key = key
        out.append((kind, h64, raw[off : off + sz]))
    return out


def lookup_entry(entries: list[tuple[int, int, bytes]], kind: int, h64: int) -> bytes | None:
    keys = [(e[0], e[1]) for e in entries]
    idx = bisect.bisect_left(keys, (kind, h64))
    if idx < len(entries) and entries[idx][0] == kind and entries[idx][1] == h64:
        return entries[idx][2]
    return None


def verify_pack(pack_file: Path, src_dir: Path | None = None) -> int:
    entries = load_pack(pack_file)
    if src_dir is not None:
        expected = collect_shaders(src_dir)
        if len(entries) != len(expected):
            raise ValueError(f"entry count mismatch: pack={len(entries)} src={len(expected)}")
        for (ek, eh, ed), (sk, sh, rel, sd) in zip(entries, expected):
            if (ek, eh) != (sk, sh) or ed != sd:
                raise ValueError(f"payload mismatch for {rel}")
    return len(entries)


def unpack_pack(pack_file: Path, out_dir: Path) -> int:
    """The reverse of pack_shaders: writes v3/{v,f}/XX/<hash>.gxp (the layout vitaGL's loose cache has)."""
    entries = load_pack(pack_file)
    for kind, h64, data in entries:
        p = out_dir / "v3" / ("f" if kind else "v") / f"{h64 >> 56:02X}" / f"{h64:016X}.gxp"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return len(entries)


def run_selftest() -> None:
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        src = root / "shader_cache"
        samples = {
            "v3/v/01/0123456789ABCDEF.gxp": b"GXP\x00vertex_shader_payload_1",
            "v3/f/FE/FEDCBA9876543210.gxp": b"GXP\x00fragment_shader_payload_2!",
            "v3/f/00/0000000000000042.gxp": b"GXP\x00frag_odd_len",
        }
        for rel, data in samples.items():
            p = src / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        out = root / "shaders.vgxpack"
        n = pack_shaders(src, out)
        assert n == 3, f"expected 3, got {n}"
        assert verify_pack(out, src) == 3
        loaded = load_pack(out)
        assert lookup_entry(loaded, 0, 0x0123456789ABCDEF) == samples["v3/v/01/0123456789ABCDEF.gxp"]
        assert lookup_entry(loaded, 1, 0xFEDCBA9876543210) == samples["v3/f/FE/FEDCBA9876543210.gxp"]
        assert lookup_entry(loaded, 1, 0x0000000000000042) == samples["v3/f/00/0000000000000042.gxp"]
        assert lookup_entry(loaded, 0, 0xDEADBEEF) is None
        assert unpack_pack(out, root / "back") == 3
        assert pack_shaders(root / "back", root / "again.vgxpack") == 3
        assert (root / "again.vgxpack").read_bytes() == out.read_bytes()
    print("pack_shaders selftest OK")


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack vitaGL shader_cache into VGXPACK1 binary.")
    ap.add_argument("--verify", action="store_true", help="verify PACK_FILE [SRC_DIR]")
    ap.add_argument("--list", action="store_true", help="list entries in PACK_FILE")
    ap.add_argument("--unpack", action="store_true", help="unpack PACK_FILE OUT_DIR")
    ap.add_argument("--selftest", action="store_true", help="run built-in self-test")
    ap.add_argument("args", nargs="*")
    ns = ap.parse_args()

    if ns.selftest:
        run_selftest()
        return 0
    if ns.unpack:
        if len(ns.args) != 2:
            ap.error("--unpack requires PACK_FILE OUT_DIR")
        print(f"unpacked {unpack_pack(Path(ns.args[0]), Path(ns.args[1]))} shaders -> {ns.args[1]}")
        return 0
    if ns.list:
        if len(ns.args) != 1:
            ap.error("--list requires PACK_FILE")
        entries = load_pack(Path(ns.args[0]))
        for kind, h64, data in entries:
            print(f"{'f' if kind else 'v'} {h64:016X} {len(data)}")
        print(f"total: {len(entries)}")
        return 0
    if ns.verify:
        if len(ns.args) not in (1, 2):
            ap.error("--verify requires PACK_FILE [SRC_DIR]")
        n = verify_pack(Path(ns.args[0]), Path(ns.args[1]) if len(ns.args) == 2 else None)
        print(f"verified {n} shaders in {ns.args[0]}")
        return 0
    if len(ns.args) != 2:
        ap.error("usage: pack_shaders.py SRC_DIR OUT_FILE")
    n = pack_shaders(Path(ns.args[0]), Path(ns.args[1]))
    print(f"packed {n} shaders -> {ns.args[1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
