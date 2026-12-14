#!/usr/bin/env python3
"""
gen_order_ld.py - Generate a GNU ld --section-ordering-file (order.ld) from
either a sampler.bin / symbolized sampler profile or a merged PGO profile.

Always preserves Vita crt0 startup sections at the very front:
  *(.text._start)
  *(.text._init_vita_newlib)
  *(.text._free_vita_newlib)

And emits each hot function using the GCC PGO .text.hot. + .text. + .text.unlikely. group:
  *(.text.hot.<sym> .text.<sym> .text.unlikely.<sym>)

Examples:
  python3 vita/scripts/gen_order_ld.py --sampler-bin sampler.bin --elf infected.elf --out order.ld
  python3 vita/scripts/gen_order_ld.py --pgo pgo_merged_dir --out order.ld
  python3 vita/scripts/gen_order_ld.py --pgo-elf infected_pgo.elf --out order.ld
"""

from __future__ import annotations

import argparse
import bisect
import collections
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple


CRT0_FIRST = (
    "_start",
    "_init_vita_newlib",
    "_free_vita_newlib",
)

# Pinned hot unprofiled runtime / vitaGL draw / NEON+AEABI memops / rend_arena / fast_tls routines
# packed right after CRT0 so the draw-loop working set stays resident in Cortex-A9's 32 KiB L1I / iTLB.
HOT_RUNTIME_PINS = (
    # libvitaGL.a hot draw / uniform / swap routines
    "vglDrawElementsDirect",
    "vglUniformShadowWritten",
    "_glDrawElements_CustomShadersIMPL",
    "glUseProgram",
    "glUniform4fv",
    "glUniformMatrix4fv",
    "vglSwapBuffers",
    "vglDrawObjects",
    "vgl_flush_uniform_buffers",
    # vita_neon_memops.cpp / vita_aeabi_memops.S
    "__wrap_memcpy",
    "__wrap_memset",
    "__wrap_memmove",
    "__wrap___aeabi_memcpy",
    "__wrap___aeabi_memcpy4",
    "__wrap___aeabi_memcpy8",
    "__wrap___aeabi_memmove",
    "__wrap___aeabi_memmove4",
    "__wrap___aeabi_memmove8",
    "__wrap___aeabi_memset",
    "__wrap___aeabi_memset4",
    "__wrap___aeabi_memset8",
    "__wrap___aeabi_memclr",
    "__wrap___aeabi_memclr4",
    "__wrap___aeabi_memclr8",
    # vita_rend_arena.cpp hot allocators
    "__wrap_malloc",
    "__wrap_free",
    "__wrap_realloc",
    "__wrap_calloc",
    "__wrap__free_r",
    "__wrap__realloc_r",
    "__wrap_malloc_usable_size",
    # vita_fasttls.c hot TLS accessors
    "__wrap___getreent",
    "__wrap_pte_osTlsGetValue",
    "__wrap___emutls_get_address",
    # vita_runtime_fixes.cpp hot semaphore wait
    "__wrap_pte_osSemaphoreCancellablePend",
)

# BinHeader layout shared by IFSAMP01 / NHSAMP01:
#   char magic[8]
#   16 x uint32 (version, index, periodUs, intervalMs, windowMs, textBase, textSize,
#                nEntries, dropped, runSamples, waitSamples, failed, pcWord, lrWord,
#                nSegs, nAnchors)
#   char stage[48]
#   4 x BinAnchor (uint32 addr, char name[28])
#   32 x BinSeg   (uint32 base, uint32 size, char name[24])
#   16 x BinSlot  (7 x uint32, char name[20])
HEADER_FIXED_FMT = "<8s16I48s"
HEADER_FIXED_SIZE = struct.calcsize(HEADER_FIXED_FMT)
ANCHOR_FMT = "<I28s"
ANCHOR_SIZE = struct.calcsize(ANCHOR_FMT)
SEG_FMT = "<II24s"
SEG_SIZE = struct.calcsize(SEG_FMT)
SLOT_FMT = "<7I20s"
SLOT_SIZE = struct.calcsize(SLOT_FMT)
ENTRY_FMT = "<4I"
ENTRY_SIZE = struct.calcsize(ENTRY_FMT)
TOTAL_HEADER_SIZE = HEADER_FIXED_SIZE + 4 * ANCHOR_SIZE + 32 * SEG_SIZE + 16 * SLOT_SIZE

RE_SAFE_SYM = re.compile(r"^[A-Za-z_.$][A-Za-z0-9_.$]*$")
RE_NM_LINE = re.compile(r"^([0-9A-Fa-f]+)(?:\s+([0-9A-Fa-f]+))?\s+([TtWw])\s+(\S+)$")
RE_GCOV_FUNC = re.compile(
    r"FUNCTION\s+ident=(\d+).*?`([^']+)'(?:\s+\S+|$)"
)
RE_GCOV_COUNTERS = re.compile(r"COUNTERS\s+arcs\s+(\d+)\s+counts")
RE_LLVM_FUNC = re.compile(r"^\s*([^:\s]+):\s*$")
RE_LLVM_MAX = re.compile(r"^\s*Maximum\s+function\s+count:\s*(\d+)")
RE_LLVM_TOTAL = re.compile(r"^\s*Function\s+count:\s*(\d+)")
RE_READELF_SEC = re.compile(r"\[\s*\d+\]\s+(\.text(?:\.hot)?\.(\S+))\s+PROGBITS\s+([0-9A-Fa-f]+)\s+([0-9A-Fa-f]+)\s+([0-9A-Fa-f]+)")

# Cold / diagnostic / destructor / STL boilerplate symbols excluded from hot .text ordering.
CPP_EXCLUDE_RX = re.compile(
    r"verify_|_verify|print_stats|dump_|init_cfg|init_mode|init_once|init_slow|_GLOBAL__sub_I_|nonvol_eq|"
    r"jrec|rec_range|finish_journal|verify_journaled|verify_single_exec|"
    r"load_slow|store_slow|D0Ev|D1Ev|D2Ev|_ZGVZ|"
    r"fast_init|save_index_cache|load_index_cache|maybe_dump|log_window|"
    r"_ZNSt10_Hashtable|_ZNSt5deque|_ZNSt6thread|"
    r"_ZNSt23_Sp_counted|_ZNSt13unordered_map|_ZNSt10unique_ptr|_ZNSt6vector|"
    r"_veneer$|L6verifyE|13verify_mirror|maybe_selftest|skip_nonvol|dispatch_.*_slow|dispatch_slow|"
    r"launch_batch_slow|do_copy_slow|call_vm_slow|vm_post_copy_cold|LazyConst"
)


def pick_tool(explicit: Optional[str], candidates: Tuple[str, ...]) -> str:
    if explicit:
        return explicit
    for c in candidates:
        found = shutil.which(c)
        if found:
            return found
    vitasdk = os.environ.get("VITASDK")
    if vitasdk:
        for c in candidates:
            p = os.path.join(vitasdk, "bin", c)
            if os.path.isfile(p):
                return p
    raise SystemExit(f"Could not find any of {candidates}; pass explicit tool path")


def is_valid_sym(sym: str) -> bool:
    if not sym or sym in CRT0_FIRST:
        return False
    if sym.startswith("$") or sym.startswith(".L"):
        return False
    if CPP_EXCLUDE_RX.search(sym):
        return False
    return bool(RE_SAFE_SYM.match(sym))


def load_elf_symbols(elf_path: str, nm_tool: Optional[str]) -> Tuple[List[Tuple[int, int, str]], Dict[str, int]]:
    nm = pick_tool(nm_tool, ("arm-vita-eabi-nm", "llvm-nm", "nm"))
    cmd = [nm, "-n", "-S", "--defined-only", elf_path]
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        cmd = [nm, "-n", "--defined-only", elf_path]
        res = subprocess.run(cmd, capture_output=True, text=True, check=True)

    raw_syms: List[Tuple[int, int, str]] = []
    sym_addr: Dict[str, int] = {}
    for line in res.stdout.splitlines():
        m = RE_NM_LINE.match(line.strip())
        if not m:
            continue
        addr = int(m.group(1), 16) & ~1
        size = int(m.group(2), 16) if m.group(2) else 0
        name = m.group(4)
        sym_addr.setdefault(name, addr)
        if name.startswith("$"):
            continue
        raw_syms.append((addr, size, name))

    raw_syms.sort(key=lambda x: (x[0], -x[1]))
    # Deduplicate same-address aliases preferring non-local/longer-sized symbols, and fill missing sizes.
    syms: List[Tuple[int, int, str]] = []
    for addr, size, name in raw_syms:
        if syms and syms[-1][0] == addr:
            continue
        syms.append((addr, size, name))

    filled: List[Tuple[int, int, str]] = []
    for i, (addr, size, name) in enumerate(syms):
        if size == 0:
            if i + 1 < len(syms):
                size = max(2, syms[i + 1][0] - addr)
            else:
                size = 0x1000
        filled.append((addr, size, name))
    return filled, sym_addr


def symbolize_sampler_bin(
    bin_path: str, elf_path: str, nm_tool: Optional[str], lr_weight: float
) -> Tuple[collections.Counter, Dict[str, object]]:
    data = Path(bin_path).read_bytes()
    if len(data) < TOTAL_HEADER_SIZE:
        raise ValueError(f"{bin_path}: truncated sampler.bin ({len(data)} < {TOTAL_HEADER_SIZE})")

    hdr_vals = struct.unpack_from(HEADER_FIXED_FMT, data, 0)
    magic = hdr_vals[0]
    if magic not in (b"IFSAMP01", b"NHSAMP01"):
        raise ValueError(f"{bin_path}: unexpected magic {magic!r}")

    (
        _magic,
        _version,
        _index,
        period_us,
        _interval_ms,
        window_ms,
        text_base,
        text_size,
        n_entries,
        dropped,
        run_samples,
        wait_samples,
        failed,
        _pc_word,
        _lr_word,
        n_segs,
        n_anchors,
        _stage,
    ) = hdr_vals

    off = HEADER_FIXED_SIZE
    anchors: List[Tuple[int, str]] = []
    for i in range(4):
        addr, raw_nm = struct.unpack_from(ANCHOR_FMT, data, off + i * ANCHOR_SIZE)
        nm = raw_nm.split(b"\x00", 1)[0].decode("ascii", "replace")
        if i < n_anchors and addr and nm:
            anchors.append((addr & ~1, nm))
    off += 4 * ANCHOR_SIZE + 32 * SEG_SIZE + 16 * SLOT_SIZE

    syms, sym_addr = load_elf_symbols(elf_path, nm_tool)
    if not syms:
        raise ValueError(f"No text symbols found in {elf_path}")

    slides: List[Tuple[str, int]] = []
    for rt_addr, nm in anchors:
        if nm in sym_addr:
            slides.append((nm, rt_addr - sym_addr[nm]))

    if slides:
        unique_slides = {s for _, s in slides}
        if len(unique_slides) != 1:
            detail = ", ".join(f"{nm}:{sl:#x}" for nm, sl in slides)
            raise ValueError(f"Anchor ASLR slide mismatch ({detail}) - ELF does not match sampler.bin")
        slide = slides[0][1]
    elif text_base:
        slide = text_base - syms[0][0]
    else:
        slide = 0

    addrs = [a for a, _, _ in syms]

    def lookup(rt_pc: int) -> Optional[str]:
        if not rt_pc:
            return None
        pc = (rt_pc & ~1) - slide
        idx = bisect.bisect_right(addrs, pc) - 1
        if idx < 0:
            return None
        sa, sz, name = syms[idx]
        if sa <= pc < sa + sz:
            return name
        return None

    counts: collections.Counter = collections.Counter()
    avail = min(n_entries, (len(data) - TOTAL_HEADER_SIZE) // ENTRY_SIZE)
    in_text_hits = 0
    for i in range(avail):
        pc, lr, meta, cnt = struct.unpack_from(ENTRY_FMT, data, off + i * ENTRY_SIZE)
        kind = (meta >> 8) & 1
        if kind != 0 or cnt == 0:
            continue
        sym_pc = lookup(pc)
        if sym_pc and is_valid_sym(sym_pc):
            counts[sym_pc] += float(cnt)
            in_text_hits += cnt
        if lr_weight > 0.0 and lr:
            sym_lr = lookup(lr)
            if sym_lr and sym_lr != sym_pc and is_valid_sym(sym_lr):
                counts[sym_lr] += float(cnt) * lr_weight

    meta_info = {
        "magic": magic.decode("ascii"),
        "period_us": period_us,
        "window_ms": window_ms,
        "run_samples": run_samples,
        "wait_samples": wait_samples,
        "dropped": dropped,
        "failed": failed,
        "slide": slide,
        "anchors": len(slides),
        "text_base": text_base,
        "text_size": text_size,
        "symbolized_samples": in_text_hits,
    }
    return counts, meta_info


def parse_text_profile(path: str) -> collections.Counter:
    text = Path(path).read_text(encoding="utf-8", errors="replace").strip()
    counts: collections.Counter = collections.Counter()
    if not text:
        return counts
    if text.startswith("{") or text.startswith("["):
        obj = json.loads(text)
        if isinstance(obj, dict):
            for k, v in obj.items():
                if is_valid_sym(str(k)):
                    counts[str(k)] += float(v)
            return counts
        if isinstance(obj, list):
            for row in obj:
                if isinstance(row, dict):
                    sym = row.get("symbol") or row.get("name") or row.get("func")
                    cnt = row.get("count") or row.get("samples") or row.get("weight") or 0
                    if sym and is_valid_sym(str(sym)):
                        counts[str(sym)] += float(cnt)
            return counts

    # Detect llvm-profdata show --all-functions --counts
    cur_fn: Optional[str] = None
    llvm_mode = False
    for raw in text.splitlines():
        line = raw.rstrip()
        if not line or line.lstrip().startswith("#") or line.lstrip().startswith("//"):
            continue
        m_max = RE_LLVM_MAX.match(line)
        if m_max and cur_fn:
            llvm_mode = True
            val = float(m_max.group(1))
            if val > 0 and is_valid_sym(cur_fn):
                counts[cur_fn] = max(counts[cur_fn], val)
            continue
        m_tot = RE_LLVM_TOTAL.match(line)
        if m_tot and cur_fn:
            llvm_mode = True
            val = float(m_tot.group(1))
            if val > 0 and is_valid_sym(cur_fn) and counts[cur_fn] == 0:
                counts[cur_fn] = val
            continue
        m_fn = RE_LLVM_FUNC.match(line)
        if m_fn and not line.startswith(" "):
            cur_fn = m_fn.group(1)
            continue
        if llvm_mode:
            continue

        # Generic whitespace / CSV / pct-prefixed lines:
        # e.g. "12345 f_08804000", "f_08804000 12345", "12.3% 456 f_08804000"
        toks = line.replace(",", " ").split()
        if len(toks) < 2:
            continue
        sym: Optional[str] = None
        val: Optional[float] = None
        for tk in toks:
            if tk.endswith("%"):
                continue
            try:
                num = float(int(tk, 0)) if tk.startswith(("0x", "0X")) else float(tk)
                if val is None:
                    val = num
                continue
            except ValueError:
                pass
            if sym is None and is_valid_sym(tk):
                sym = tk
        if sym and val is not None and val > 0:
            counts[sym] += val
    return counts


def parse_gcov_dir_or_file(
    pgo_path: str, gcno_dir: Optional[str], gcov_dump_tool: Optional[str]
) -> collections.Counter:
    p = Path(pgo_path)
    if p.is_file() and p.suffix not in (".gcda", ".gcno"):
        return parse_text_profile(pgo_path)

    gcov_dump = pick_tool(gcov_dump_tool, ("arm-vita-eabi-gcov-dump", "gcov-dump"))
    gcda_files = [p] if p.is_file() else sorted(p.rglob("*.gcda"))
    gcno_root = Path(gcno_dir) if gcno_dir else (p.parent if p.is_file() else p)
    gcno_files = sorted(gcno_root.rglob("*.gcno"))

    # Map (stem, ident) -> function name from .gcno files if available.
    ident_to_name: Dict[Tuple[str, str], str] = {}
    ident_only_name: Dict[str, str] = {}
    for gf in gcno_files:
        res = subprocess.run([gcov_dump, "-l", str(gf)], capture_output=True, text=True, check=False)
        if res.returncode != 0:
            continue
        stem = gf.stem
        for line in res.stdout.splitlines():
            m = RE_GCOV_FUNC.search(line)
            if m:
                ident, fn = m.group(1), m.group(2)
                ident_to_name[(stem, ident)] = fn
                ident_only_name.setdefault(ident, fn)

    counts: collections.Counter = collections.Counter()
    for df in gcda_files:
        res = subprocess.run([gcov_dump, "-l", str(df)], capture_output=True, text=True, check=False)
        if res.returncode != 0:
            continue
        stem = df.stem
        cur_ident: Optional[str] = None
        cur_name: Optional[str] = None
        in_arcs = False
        for line in res.stdout.splitlines():
            mf = RE_GCOV_FUNC.search(line)
            if mf:
                cur_ident = mf.group(1)
                cur_name = mf.group(2)
                in_arcs = False
                continue
            if "FUNCTION" in line and "ident=" in line:
                mi = re.search(r"ident=(\d+)", line)
                cur_ident = mi.group(1) if mi else None
                cur_name = ident_to_name.get((stem, cur_ident or ""), ident_only_name.get(cur_ident or ""))
                in_arcs = False
                continue
            if RE_GCOV_COUNTERS.search(line):
                in_arcs = True
                continue
            if in_arcs:
                if re.match(r"^\S+:\s+[0-9a-fA-F]{8}:", line):
                    in_arcs = False
                    continue
                if cur_name and is_valid_sym(cur_name):
                    # Sum or take max arc counts in the function as hotness proxy.
                    for num_s in re.findall(r"\b\d+\b", line.split(":", 1)[-1]):
                        v = int(num_s)
                        if v > counts[cur_name]:
                            counts[cur_name] = float(v)
    return counts


def parse_pgo_elf_hot_sections(elf_path: str, readelf_tool: Optional[str]) -> collections.Counter:
    readelf = pick_tool(readelf_tool, ("arm-vita-eabi-readelf", "llvm-readelf", "readelf"))
    res = subprocess.run([readelf, "-SW", elf_path], capture_output=True, text=True, check=True)
    counts: collections.Counter = collections.Counter()
    hot_rank = 1_000_000.0
    for line in res.stdout.splitlines():
        m = RE_READELF_SEC.search(line)
        if not m:
            continue
        sec_name, sym = m.group(1), m.group(2)
        if sec_name.startswith(".text.hot.") and is_valid_sym(sym):
            counts[sym] = hot_rank
            hot_rank -= 1.0
    return counts


def emit_order_ld(
    ranked_syms: List[Tuple[str, float]],
    out_path: str,
    header_comment: str,
    top_n: int,
    min_count: float,
    coverage: float = 0.96,
    min_funcs: int = 64,
) -> int:
    lines = [
        f"/* {header_comment} */",
        ".text : {",
        "  /* Vita crt0 first (entry _start; keep startup + newlib init/fini at the front) */",
        "  *(.text._start)",
        "  *(.text._init_vita_newlib)",
        "  *(.text._free_vita_newlib)",
    ]
    seen = set(CRT0_FIRST)
    lines.append("  /* Hot vitaGL draw, NEON/AEABI memops, rend_arena & fast_tls pinned near front */")
    for sym in HOT_RUNTIME_PINS:
        if sym not in seen and RE_SAFE_SYM.match(sym):
            seen.add(sym)
            lines.append(f"  *(.text.hot.{sym} .text.{sym} .text.unlikely.{sym})")
    eligible: List[Tuple[str, float]] = []
    for sym, weight in ranked_syms:
        if weight < min_count:
            continue
        if sym in seen or not is_valid_sym(sym):
            continue
        seen.add(sym)
        eligible.append((sym, weight))

    total_weight = sum(w for _, w in eligible)
    cum_weight = 0.0
    emitted = 0
    for sym, weight in eligible:
        lines.append(f"  *(.text.hot.{sym} .text.{sym} .text.unlikely.{sym})")
        emitted += 1
        cum_weight += weight
        if top_n > 0 and emitted >= top_n:
            break
        if 0.0 < coverage < 1.0 and total_weight > 0.0 and emitted >= min_funcs:
            if (cum_weight / total_weight) >= coverage:
                break
    lines.append("}")
    out_file = Path(out_path)
    out_file.parent.mkdir(parents=True, exist_ok=True)
    out_file.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return emitted


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate GNU ld --section-ordering-file (order.ld)")
    ap.add_argument("--sampler-bin", help="Path to sampler.bin (IFSAMP01 / NHSAMP01)")
    ap.add_argument("--sampler-txt", help="Path to pre-symbolized sampler text/JSON profile")
    ap.add_argument("--pgo", help="Path to merged PGO .gcda dir, gcov-dump text, llvm-profdata show text, or JSON")
    ap.add_argument("--pgo-elf", help="Path to PGO-built ELF to extract .text.hot.<sym> sections")
    ap.add_argument("--elf", help="Path to unstripped ELF (required with --sampler-bin)")
    ap.add_argument("--gcno-dir", help="Optional .gcno directory matching --pgo .gcda dir")
    ap.add_argument("--out", required=True, help="Output order.ld path")
    ap.add_argument("--top", type=int, default=1000, help="Max hot symbols to emit (0 = all, default 1000)")
    ap.add_argument("--coverage", type=float, default=0.96, help="Cumulative weight coverage cutoff in (0, 1); 0 or 1 disables (default 0.96)")
    ap.add_argument("--min-funcs", type=int, default=64, help="Minimum symbols emitted before --coverage stops (default 64)")
    ap.add_argument("--min-count", type=float, default=1.0, help="Minimum sample/profile count (default 1)")
    ap.add_argument("--lr-weight", type=float, default=0.5, help="Optional LR caller weight for sampler.bin (default 0.5)")
    ap.add_argument("--nm", help="Override nm executable")
    ap.add_argument("--gcov-dump", help="Override gcov-dump executable")
    ap.add_argument("--readelf", help="Override readelf executable")
    ap.add_argument("--summary", action="store_true", help="Print top 25 ranked functions to stderr")
    args = ap.parse_args()

    if not any((args.sampler_bin, args.sampler_txt, args.pgo, args.pgo_elf)):
        ap.error("one of --sampler-bin, --sampler-txt, --pgo, or --pgo-elf is required")
    if args.coverage < 0.0 or args.coverage > 1.0:
        ap.error("--coverage must be between 0.0 and 1.0")
    if args.min_funcs < 0:
        ap.error("--min-funcs must be non-negative")

    source_counts: List[collections.Counter] = []
    meta_notes: List[str] = []
    if args.sampler_bin:
        if not args.elf:
            ap.error("--sampler-bin requires --elf")
        c, meta = symbolize_sampler_bin(args.sampler_bin, args.elf, args.nm, args.lr_weight)
        source_counts.append(c)
        meta_notes.append(
            f"sampler.bin (slide={meta['slide']:#x}, run={meta['run_samples']}, sym={meta['symbolized_samples']})"
        )
    if args.sampler_txt:
        source_counts.append(parse_text_profile(args.sampler_txt))
        meta_notes.append(os.path.basename(args.sampler_txt))
    if args.pgo:
        source_counts.append(parse_gcov_dir_or_file(args.pgo, args.gcno_dir, args.gcov_dump))
        meta_notes.append(f"PGO {os.path.basename(args.pgo)}")
    if args.pgo_elf:
        source_counts.append(parse_pgo_elf_hot_sections(args.pgo_elf, args.readelf))
        meta_notes.append(f".text.hot in {os.path.basename(args.pgo_elf)}")

    if len(source_counts) == 1:
        counts = source_counts[0]
    else:
        counts = collections.Counter()
        totals = [sum(c.values()) for c in source_counts]
        ref_total = max((t for t in totals if t > 0.0), default=0.0)
        for c, tot in zip(source_counts, totals):
            if tot <= 0.0:
                continue
            scale = ref_total / tot
            for sym, val in c.items():
                counts[sym] += val * scale
    meta_note = "Generated by vita/scripts/gen_order_ld.py from " + " + ".join(meta_notes)

    ranked = sorted(counts.items(), key=lambda kv: (-kv[1], kv[0]))
    emitted = emit_order_ld(
        ranked,
        args.out,
        meta_note,
        args.top,
        args.min_count,
        coverage=args.coverage,
        min_funcs=args.min_funcs,
    )
    print(f"gen_order_ld: wrote {emitted} hot section rules to {args.out}", file=sys.stderr)

    if args.summary:
        total = sum(w for _, w in ranked) or 1.0
        for sym, w in ranked[:25]:
            print(f"  {100.0 * w / total:5.2f}%  {w:12.1f}  {sym}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
