#!/usr/bin/env python3
"""Automated VPK closure gate for Infected PS Vita builds.

Inspects a built .vpk (ZIP) and verifies:
  1. Core package entries: eboot.bin, sce_sys/param.sfo (\x00PSF), module/infected_core3.skprx
  2. LiveArea assets:
       - sce_sys/icon0.png                  (128x128, 8-bit color-type 3 paletted PNG)
       - sce_sys/pic0.png                   (960x544, 8-bit color-type 3 paletted PNG)
       - sce_sys/livearea/contents/bg.png   (840x500, 8-bit color-type 3 paletted PNG)
       - sce_sys/livearea/contents/startup.png (280x158, 8-bit color-type 3 paletted PNG)
       - sce_sys/livearea/contents/logo0.png   (438x181, 8-bit color-type 3 paletted PNG, if present/referenced)
       - sce_sys/livearea/contents/template.xml (valid XML; every referenced image exists and is 8-bit color-type 3)
  3. Shaders:
       - shader_cache/variants.txt (non-empty)
       - shader_cache/shaders.vgxpack (or shaders.vgxpack) validated as VGXPACK1, OR >=1 .gxp under shader_cache/
  4. Public-repo / privacy hygiene:
       - Zero forbidden personal filesystem paths or RFC1918 local IP literals in zip names or payloads.

Usage:
  checkvpk_closure.py PATH/TO/infected.vpk [--allow-no-shaders]
  checkvpk_closure.py --selftest
"""

from __future__ import annotations

import argparse
import re
import struct
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Tuple

PNG_SIG = b"\x89PNG\r\n\x1a\n"

REQUIRED_PNG_SPECS: Dict[str, Tuple[int, int]] = {
    "sce_sys/icon0.png": (128, 128),
    "sce_sys/pic0.png": (960, 544),
    "sce_sys/livearea/contents/bg.png": (840, 500),
    "sce_sys/livearea/contents/startup.png": (280, 158),
}

OPTIONAL_PNG_SPECS: Dict[str, Tuple[int, int]] = {
    "sce_sys/livearea/contents/logo0.png": (438, 181),
}

FORBIDDEN_PATTERNS: List[Tuple[str, re.Pattern[bytes]]] = [
    ("macOS user home path", re.compile(rb"/Users/[A-Za-z0-9._-]+")),
    ("Linux user home path", re.compile(rb"/home/[A-Za-z0-9._-]+")),
    ("Windows user home path", re.compile(rb"[A-Za-z]:[/\\]Users[/\\][A-Za-z0-9._-]+")),
    (
        "private RFC1918 IPv4",
        re.compile(
            rb"(?<![0-9.])(?:192\.168\.\d{1,3}\.\d{1,3}|10\.\d{1,3}\.\d{1,3}\.\d{1,3}|"
            rb"172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})(?![0-9.])"
        ),
    ),
]


def parse_png_indexed(data: bytes, expected_size: Optional[Tuple[int, int]] = None) -> Tuple[int, int]:
    """Verifies a PNG is 8-bit indexed (color-type 3) with a valid PLTE and returns (width, height)."""
    if len(data) < 8 + 12 + 13:
        raise ValueError("truncated PNG")
    if data[:8] != PNG_SIG:
        raise ValueError("missing PNG signature")

    pos = 8
    width = height = bit_depth = color_type = -1
    saw_ihdr = False
    saw_plte = False
    saw_idat = False
    saw_iend = False

    while pos + 8 <= len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        ctype = data[pos + 4 : pos + 8]
        pos += 8
        if pos + length + 4 > len(data):
            raise ValueError(f"truncated PNG chunk {ctype!r}")
        payload = data[pos : pos + length]
        pos += length
        crc_got = struct.unpack_from(">I", data, pos)[0]
        pos += 4
        crc_exp = zlib.crc32(ctype + payload) & 0xFFFFFFFF
        if crc_got != crc_exp:
            raise ValueError(f"PNG chunk {ctype!r} CRC mismatch")

        if ctype == b"IHDR":
            if length != 13 or saw_ihdr:
                raise ValueError("malformed IHDR")
            width, height, bit_depth, color_type, comp, flt, interlace = struct.unpack(
                ">IIBBBBB", payload
            )
            saw_ihdr = True
            if comp != 0 or flt != 0 or interlace not in (0, 1):
                raise ValueError("invalid PNG compression/filter/interlace")
        elif ctype == b"PLTE":
            if length == 0 or length % 3 != 0 or length > 256 * 3:
                raise ValueError(f"invalid PLTE length {length}")
            saw_plte = True
        elif ctype == b"IDAT":
            saw_idat = True
        elif ctype == b"IEND":
            saw_iend = True
            break

    if not (saw_ihdr and saw_idat and saw_iend):
        raise ValueError("PNG missing required chunks (IHDR/IDAT/IEND)")
    if color_type != 3:
        raise ValueError(f"PNG color_type={color_type} (expected 3 = indexed/paletted)")
    if bit_depth != 8:
        raise ValueError(f"PNG bit_depth={bit_depth} (expected 8; Vita rejects <8bpp indexed)")
    if not saw_plte:
        raise ValueError("indexed PNG missing PLTE palette chunk")
    if expected_size is not None and (width, height) != expected_size:
        raise ValueError(f"dimensions {width}x{height} != expected {expected_size[0]}x{expected_size[1]}")
    return width, height


def verify_vgxpack(blob: bytes) -> int:
    """Validates an embedded VGXPACK1 shader pack (matching vitaGL custom_shaders.c) and returns entry count."""
    if len(blob) < 16:
        raise ValueError("shaders.vgxpack truncated")
    magic, count, data_start = struct.unpack_from("<8sII", blob, 0)
    if magic != b"VGXPACK1":
        raise ValueError(f"shaders.vgxpack bad magic {magic!r}")
    if count > (len(blob) - 16) // 24 or 16 + count * 24 > data_start or data_start > len(blob):
        raise ValueError("shaders.vgxpack index table / data_start out of bounds")
    prev: Optional[Tuple[int, int]] = None
    for i in range(count):
        h64, kind, data_off, data_len, _pad = struct.unpack_from("<QIIII", blob, 16 + i * 24)
        if kind > 1:
            raise ValueError(f"shaders.vgxpack entry {i} invalid kind {kind}")
        key = (kind, h64)
        if prev is not None and key <= prev:
            raise ValueError(f"shaders.vgxpack entry {i} not strictly sorted by (kind, hash)")
        prev = key
        if data_off < data_start or data_len == 0 or data_len > len(blob) or data_off > len(blob) - data_len:
            raise ValueError(f"shaders.vgxpack entry {i} bad payload bounds")
    return count


def scan_forbidden(label: str, data: bytes, errors: List[str]) -> None:
    for desc, pat in FORBIDDEN_PATTERNS:
        m = pat.search(data)
        if m:
            snippet = m.group(0).decode("utf-8", errors="replace")
            errors.append(f"forbidden {desc} in {label}: {snippet!r}")


def check_vpk(vpk_path: Path, allow_no_shaders: bool = False) -> Tuple[List[str], Dict[str, int]]:
    """Checks a VPK file and returns (errors, stats)."""
    errors: List[str] = []
    stats: Dict[str, int] = {"entries": 0, "gxp_files": 0, "vgxpack_shaders": 0}

    if not vpk_path.is_file():
        return [f"VPK not found: {vpk_path}"], stats

    try:
        zf = zipfile.ZipFile(vpk_path, "r")
    except zipfile.BadZipFile as exc:
        return [f"invalid VPK/ZIP: {exc}"], stats

    with zf:
        bad_member = zf.testzip()
        if bad_member is not None:
            errors.append(f"ZIP CRC error in member: {bad_member}")

        names = zf.namelist()
        name_set = set(names)
        stats["entries"] = len(names)

        for n in names:
            scan_forbidden(f"zip path {n}", n.encode("utf-8", errors="replace"), errors)

        # 1. Core files
        if "eboot.bin" not in name_set:
            errors.append("missing eboot.bin")
        elif zf.getinfo("eboot.bin").file_size == 0:
            errors.append("eboot.bin is empty")

        if "sce_sys/param.sfo" not in name_set:
            errors.append("missing sce_sys/param.sfo")
        else:
            sfo = zf.read("sce_sys/param.sfo")
            if len(sfo) < 20 or sfo[:4] != b"\x00PSF":
                errors.append("sce_sys/param.sfo is not a valid PSF file")

        if "module/infected_core3.skprx" not in name_set:
            errors.append("missing module/infected_core3.skprx")
        elif zf.getinfo("module/infected_core3.skprx").file_size == 0:
            errors.append("module/infected_core3.skprx is empty")

        # 2. LiveArea PNG assets
        for rel, dims in REQUIRED_PNG_SPECS.items():
            if rel not in name_set:
                errors.append(f"missing LiveArea asset: {rel}")
                continue
            try:
                parse_png_indexed(zf.read(rel), dims)
            except ValueError as exc:
                errors.append(f"{rel}: {exc}")

        for rel, dims in OPTIONAL_PNG_SPECS.items():
            if rel in name_set:
                try:
                    parse_png_indexed(zf.read(rel), dims)
                except ValueError as exc:
                    errors.append(f"{rel}: {exc}")

        # 3. template.xml + referenced images
        tpl_path = "sce_sys/livearea/contents/template.xml"
        if tpl_path not in name_set:
            errors.append(f"missing {tpl_path}")
        else:
            try:
                root = ET.fromstring(zf.read(tpl_path).decode("utf-8"))
                if root.tag != "livearea":
                    errors.append(f"{tpl_path}: unexpected root element <{root.tag}>")
                for tag in ("image", "startup-image"):
                    for el in root.iter(tag):
                        if el.text:
                            img_name = el.text.strip()
                            full = f"sce_sys/livearea/contents/{img_name}"
                            if full not in name_set:
                                errors.append(f"{tpl_path}: referenced image missing: {full}")
                            elif full not in REQUIRED_PNG_SPECS and full not in OPTIONAL_PNG_SPECS:
                                try:
                                    parse_png_indexed(zf.read(full), None)
                                except ValueError as exc:
                                    errors.append(f"{full}: {exc}")
            except (UnicodeDecodeError, ET.ParseError) as exc:
                errors.append(f"{tpl_path}: invalid XML ({exc})")

        # 4. Shader cache & variants.txt
        if "shader_cache/variants.txt" not in name_set:
            errors.append("missing shader_cache/variants.txt")
        elif zf.getinfo("shader_cache/variants.txt").file_size == 0:
            errors.append("shader_cache/variants.txt is empty")

        gxp_entries = [n for n in names if n.startswith("shader_cache/") and n.lower().endswith(".gxp")]
        stats["gxp_files"] = len(gxp_entries)

        pack_entry = None
        for candidate in ("shader_cache/shaders.vgxpack", "shaders.vgxpack"):
            if candidate in name_set:
                pack_entry = candidate
                break

        if pack_entry is not None:
            try:
                stats["vgxpack_shaders"] = verify_vgxpack(zf.read(pack_entry))
            except ValueError as exc:
                errors.append(f"{pack_entry}: {exc}")

        if not allow_no_shaders and pack_entry is None and len(gxp_entries) == 0:
            errors.append("no shader cache present (neither shaders.vgxpack nor shader_cache/*.gxp)")

        # 5. Forbidden personal strings / paths scan across all entries
        for n in names:
            scan_forbidden(n, zf.read(n), errors)

    return errors, stats


def _make_indexed_png(w: int, h: int, color_type: int = 3, bit_depth: int = 8) -> bytes:
    """Builds a minimal valid PNG in memory for self-testing."""
    ihdr = struct.pack(">IIBBBBB", w, h, bit_depth, color_type, 0, 0, 0)
    raw_row = b"\x00" + (b"\x01" * w if color_type == 3 else b"\x01\x02\x03\xff" * w)
    idat = zlib.compress(raw_row * h)

    def chunk(tag: bytes, body: bytes) -> bytes:
        crc = zlib.crc32(tag + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", crc)

    parts = [PNG_SIG, chunk(b"IHDR", ihdr)]
    if color_type == 3:
        plte = bytes([i % 256 for i in range(256 * 3)])
        parts.append(chunk(b"PLTE", plte))
    parts.append(chunk(b"IDAT", idat))
    parts.append(chunk(b"IEND", b""))
    return b"".join(parts)


def run_selftest() -> None:
    scripts_dir = str(Path(__file__).resolve().parent)
    if scripts_dir not in sys.path:
        sys.path.insert(0, scripts_dir)
    from pack_shaders import build_pack_bytes

    def build_valid_vpk(path: Path, overrides: Optional[Dict[str, Optional[bytes]]] = None) -> None:
        pack_blob = build_pack_bytes([("v3/f/ab/abcdef0123456789.gxp", b"GXP\x00test")])
        files: Dict[str, bytes] = {
            "eboot.bin": b"SCE\x00ELF_FAKE",
            "sce_sys/param.sfo": b"\x00PSF\x01\x01\x00\x00" + b"\x00" * 16,
            "module/infected_core3.skprx": b"SCE_MODULE_FAKE",
            "sce_sys/icon0.png": _make_indexed_png(128, 128),
            "sce_sys/pic0.png": _make_indexed_png(960, 544),
            "sce_sys/livearea/contents/bg.png": _make_indexed_png(840, 500),
            "sce_sys/livearea/contents/startup.png": _make_indexed_png(280, 158),
            "sce_sys/livearea/contents/logo0.png": _make_indexed_png(438, 181),
            "sce_sys/livearea/contents/template.xml": (
                b'<?xml version="1.0" encoding="utf-8"?>\n'
                b'<livearea style="psmobile" format-ver="01.00" content-rev="1">\n'
                b'  <livearea-background><image>bg.png</image></livearea-background>\n'
                b'  <gate><startup-image>startup.png</startup-image></gate>\n'
                b'  <frame id="frame1"><liveitem><image>logo0.png</image></liveitem></frame>\n'
                b'</livearea>\n'
            ),
            "shader_cache/variants.txt": b"# portablekit-gl-variants 1\n0x1129\n",
            "shader_cache/shaders.vgxpack": pack_blob,
        }
        if overrides:
            for k, v in overrides.items():
                if v is None:
                    files.pop(k, None)
                else:
                    files[k] = v
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for k, v in files.items():
                zf.writestr(k, v)

    with tempfile.TemporaryDirectory(prefix="vpk_closure_test_") as td:
        root = Path(td)
        ok_vpk = root / "ok.vpk"
        build_valid_vpk(ok_vpk)
        errs, st = check_vpk(ok_vpk)
        assert not errs, f"valid VPK failed: {errs}"
        assert st["vgxpack_shaders"] == 1

        # Negative 1: RGBA icon0 (color_type=6) must be rejected
        bad_rgba = root / "bad_rgba.vpk"
        build_valid_vpk(bad_rgba, {"sce_sys/icon0.png": _make_indexed_png(128, 128, color_type=6)})
        errs, _ = check_vpk(bad_rgba)
        assert any("color_type=6" in e for e in errs), errs

        # Negative 2: missing core3 skprx must fail
        bad_skprx = root / "bad_skprx.vpk"
        build_valid_vpk(bad_skprx, {"module/infected_core3.skprx": None})
        errs, _ = check_vpk(bad_skprx)
        assert any("infected_core3.skprx" in e for e in errs), errs

        # Negative 3: missing shaders must fail unless --allow-no-shaders
        no_sh = root / "no_shaders.vpk"
        build_valid_vpk(no_sh, {"shader_cache/shaders.vgxpack": None})
        errs, _ = check_vpk(no_sh)
        assert any("no shader cache" in e for e in errs), errs
        errs2, _ = check_vpk(no_sh, allow_no_shaders=True)
        assert not errs2, errs2

        # Negative 4: leaked personal path must fail
        leak = root / "leak.vpk"
        build_valid_vpk(leak, {"eboot.bin": b"SCE\x00/Users/devuser/secret/file"})
        errs, _ = check_vpk(leak)
        assert any("macOS user home path" in e for e in errs), errs

    print("checkvpk_closure.py: selftest PASSED")


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description="Verify VPK closure requirements for Infected PS Vita")
    ap.add_argument("vpk", nargs="?", help="path to infected.vpk")
    ap.add_argument("--allow-no-shaders", action="store_true", help="do not require shaders.vgxpack or *.gxp")
    ap.add_argument("--selftest", action="store_true", help="run unit self-tests")
    ns = ap.parse_args(argv)

    if ns.selftest:
        run_selftest()
        return 0
    if not ns.vpk:
        ap.error("VPK path required (or pass --selftest)")

    errors, stats = check_vpk(Path(ns.vpk), allow_no_shaders=ns.allow_no_shaders)
    if errors:
        print(f"FAIL: {ns.vpk} ({len(errors)} error(s))", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1

    print(
        f"PASS: {ns.vpk} ({stats['entries']} entries, "
        f"{stats['vgxpack_shaders']} packed shader(s), {stats['gxp_files']} loose .gxp)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
