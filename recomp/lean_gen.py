#!/usr/bin/env python3
"""lean_gen.py - total static recompiler (guest PSP MIPS / Allegrex -> C++), "lean" form.

    python3 recomp/lean_gen.py --profile recomp/infected_profile.json --out private/gen

Writes into --out:
    lean_decls.h        prototypes of every f_ADDR / t_ADDR
    lean_NNN.cpp        translation units (functions in address order)
    lean_table.cpp      g_lean_entry[], g_lean_entry_count, hook switches
    manifest.json       per function: address, size, form, signature, reasons, hooks, TU
    (lean_abi.h / lean_vfpu.h stay in recomp/; compile with -I recomp -I <PortableKit>/include)

Every guest function gets a typed or regfile body plus a t_ADDR thunk and a g_lean_entry slot; a direct call target that
is not a known function would become an explicit pk_guest_call(pc) fallback listed in the manifest (none today).
"""
import io, argparse, collections, json, os, pickle, re, struct, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.setrecursionlimit(200000)

from leangen import pipeline, analysis, abi, emit
from leangen.abi import params, rset, cpu_ref, ret_type, reg_name
from leangen.mips import F, SP

BASE = 0x08804000

# ---------------------------------------------------------------------- --fold-rodata
class RodataMap:
    """Immutable ELF .rodata/.rodata.cst*/.rodata.str* ranges, excluding writable sections and relocatable words."""
    def __init__(self, im, boot_path=None):
        self.base = im.base
        self.img = im.img
        self.ranges = []
        self.reloc_words = set()
        if not getattr(im, 'sections', None):
            return

        writable_names = set()
        if boot_path and os.path.isfile(boot_path):
            try:
                boot = open(boot_path, 'rb').read()
                if len(boot) >= 52 and boot[:4] == b'\x7fELF':
                    e_shoff, = struct.unpack_from('<I', boot, 32)
                    e_shnum, e_shstrndx = struct.unpack_from('<HH', boot, 48)
                    secs = [struct.unpack_from('<10I', boot, e_shoff + 40 * i) for i in range(e_shnum)]
                    stroff = secs[e_shstrndx][4]
                    for s in secs:
                        nm = boot[stroff + s[0]:boot.index(b'\0', stroff + s[0])].decode('ascii', 'replace')
                        if s[2] & 0x1:  # SHF_WRITE
                            writable_names.add(nm)
            except (OSError, ValueError, struct.error):
                pass

        for s in im.sections:
            nm = s.get('name', '')
            if s.get('type') != 1 or s.get('size', 0) <= 0:
                continue
            if nm in writable_names:
                continue
            if not (nm == '.rodata' or nm.startswith('.rodata.cst') or nm.startswith('.rodata.str')):
                continue
            va0 = self.base + s['addr']
            va1 = va0 + s['size']
            if va0 < self.base or va1 > self.base + len(self.img):
                continue
            self.ranges.append((va0, va1))
        self.ranges.sort()

        for r in getattr(im, 'relocs', ()):
            r_addr = r[0]
            self.reloc_words.add(r_addr & ~3)

    def read_const(self, ea, width, align_req):
        if (ea & (align_req - 1)) != 0:
            return None
        ok = False
        for lo, hi in self.ranges:
            if lo <= ea and ea + width <= hi:
                ok = True
                break
        if not ok:
            return None
        for b in range(0, width):
            if ((ea + b) & ~3) in self.reloc_words:
                return None
        off = ea - self.base
        if off < 0 or off + width > len(self.img):
            return None
        if width == 4:
            return struct.unpack_from('<I', self.img, off)[0]
        if width == 2:
            return struct.unpack_from('<H', self.img, off)[0]
        if width == 1:
            return self.img[off]
        return None


_RE_FUNC_HDR = re.compile(r'^(?:void|uint32_t|uint64_t|float|lean_r3)\s+(?:f|t)_[0-9A-Fa-f]+\([^)]*\)\s*\{$')
_RE_LABEL = re.compile(r'^(L\d+|L_ret):;$')
_RE_GOTO = re.compile(r'^goto\s+(L\d+|L_ret);$')
_RE_IF_GOTO = re.compile(r'^if\s*\([^)]+\)\s*goto\s+(L\d+|L_ret);$')
_RE_REG = re.compile(r'^(r\d+|sp)$')
_RE_INT = re.compile(r'^(0[xX][0-9A-Fa-f]+|\d+)[uU]?$')
_RE_ALIAS_ASSIGN = re.compile(r'^(?:uint8_t\*\s+const\s+)?(b\d+)\s*=\s*g_ram\s*\+\s*\((r\d+|sp)\s*&\s*LEAN_MASK\);$')
_RE_REG_ASSIGN = re.compile(r'^(r\d+|sp)\s*=\s*(.+);$')
_RE_LOAD_CALL = re.compile(r'^lean_(lw|lh|lhu|lb|lbu|lwc1)(_p)?\((.+)\)$')
_RE_PTR_OFF = re.compile(r'^(b\d+)(?:\s*([+-])\s*(\d+))?$')


def _eval_int_expr(expr, regs):
    s = expr.strip()
    while len(s) >= 2 and s[0] == '(' and s[-1] == ')':
        depth = 0
        wrapped = True
        for i, ch in enumerate(s):
            if ch == '(': depth += 1
            elif ch == ')':
                depth -= 1
                if depth == 0 and i != len(s) - 1:
                    wrapped = False
                    break
        if wrapped and depth == 0:
            s = s[1:-1].strip()
        else:
            break

    m = _RE_INT.match(s)
    if m:
        return int(m.group(1), 0) & 0xFFFFFFFF
    m = _RE_REG.match(s)
    if m:
        return regs.get(m.group(1))
    if s.startswith('~'):
        v = _eval_int_expr(s[1:], regs)
        return ((~v) & 0xFFFFFFFF) if v is not None else None
    if s.startswith('(int32_t)'):
        return _eval_int_expr(s[9:], regs)

    depth = 0
    for op in (' | ', ' ^ ', ' & ', ' + ', ' - ', ' << ', ' >> '):
        i = 0
        n = len(s)
        depth = 0
        while i < n:
            c = s[i]
            if c == '(': depth += 1
            elif c == ')': depth -= 1
            elif depth == 0 and s.startswith(op, i):
                a = _eval_int_expr(s[:i], regs)
                b = _eval_int_expr(s[i + len(op):], regs)
                if a is None or b is None:
                    return None
                op_s = op.strip()
                if op_s == '+': return (a + b) & 0xFFFFFFFF
                if op_s == '-': return (a - b) & 0xFFFFFFFF
                if op_s == '|': return (a | b) & 0xFFFFFFFF
                if op_s == '&': return (a & b) & 0xFFFFFFFF
                if op_s == '^': return (a ^ b) & 0xFFFFFFFF
                if op_s == '<<': return (a << (b & 31)) & 0xFFFFFFFF
                if op_s == '>>': return (a >> (b & 31)) & 0xFFFFFFFF
            i += 1
    return None


def _resolve_load_ea(kind, is_p, arg, regs, ptrs):
    if is_p:
        m = _RE_PTR_OFF.match(arg.strip())
        if not m:
            return None
        bname, sign, off_s = m.groups()
        base = ptrs.get(bname)
        if base is None:
            return None
        off = int(off_s, 10) if off_s else 0
        if sign == '-':
            return (base - off) & 0xFFFFFFFF
        return (base + off) & 0xFFFFFFFF
    return _eval_int_expr(arg, regs)


def _fold_rodata_block_cfg(lines):
    """Build basic blocks over a single function's emitted lines[1:-1]."""
    n_lines = len(lines)
    if n_lines <= 2:
        return []
    label_to_line = {}
    for idx in range(1, n_lines - 1):
        m = _RE_LABEL.match(lines[idx].strip())
        if m:
            label_to_line[m.group(1)] = idx

    starts = {1}
    i = 1
    while i < n_lines - 1:
        s = lines[i].strip()
        if _RE_LABEL.match(s):
            starts.add(i)
        elif _RE_GOTO.match(s) or _RE_IF_GOTO.match(s) or s == 'return;' or s.startswith('return ') or s.startswith('pk_fatal('):
            if i + 1 < n_lines - 1:
                starts.add(i + 1)
        elif s.startswith('switch ('):
            j = i + 1
            while j < n_lines - 1 and lines[j].strip() != '}':
                j += 1
            if j + 1 < n_lines - 1:
                starts.add(j + 1)
            i = j + 1
            continue
        i += 1

    sorted_starts = sorted(starts)
    start_to_bid = {st: bid for bid, st in enumerate(sorted_starts)}
    blocks = []
    for bid, bstart in enumerate(sorted_starts):
        bend = sorted_starts[bid + 1] if bid + 1 < len(sorted_starts) else n_lines - 1
        b_lines = []
        succs = []
        term = False
        idx = bstart
        while idx < bend:
            s = lines[idx].strip()
            if s.startswith('switch ('):
                j = idx + 1
                while j < bend and lines[j].strip() != '}':
                    for mg in re.finditer(r'goto\s+(L\d+|L_ret);', lines[j]):
                        tl = label_to_line.get(mg.group(1))
                        if tl is not None and tl in start_to_bid:
                            succs.append(start_to_bid[tl])
                    j += 1
                b_lines.extend(range(idx, min(j + 1, bend)))
                term = True
                break
            b_lines.append(idx)
            mg = _RE_GOTO.match(s)
            if mg:
                tl = label_to_line.get(mg.group(1))
                if tl is not None and tl in start_to_bid:
                    succs.append(start_to_bid[tl])
                term = True
                break
            mig = _RE_IF_GOTO.match(s)
            if mig:
                tl = label_to_line.get(mig.group(1))
                if tl is not None and tl in start_to_bid:
                    succs.append(start_to_bid[tl])
                if bid + 1 < len(sorted_starts):
                    succs.append(bid + 1)
                term = True
                break
            if s == 'return;' or s.startswith('return ') or s.startswith('pk_fatal('):
                term = True
                break
            idx += 1
        if not term and bid + 1 < len(sorted_starts):
            succs.append(bid + 1)
        uniq = []
        seen_s = set()
        for sc in succs:
            if sc not in seen_s:
                seen_s.add(sc)
                uniq.append(sc)
        blocks.append((bid, b_lines, uniq))
    return blocks


def fold_rodata_lines(lines, rmap, stats):
    if not rmap or not rmap.ranges or len(lines) <= 2:
        return lines
    blocks = _fold_rodata_block_cfg(lines)
    if not blocks:
        return lines

    def step_stmt(line, regs, ptrs, emit_fold):
        s = line.strip()
        if not s or _RE_LABEL.match(s):
            return line
        ma = _RE_ALIAS_ASSIGN.match(s)
        if ma:
            bname, rname = ma.groups()
            rv = regs.get(rname)
            if rv is not None:
                ptrs[bname] = rv
            else:
                ptrs.pop(bname, None)
            return line

        # Multi-return unpack block or conditional move (`if (...) rD = ...;`): invalidate any assigned GPRs.
        if s.startswith('{') or s.startswith('if ('):
            for rm in re.finditer(r'\b(r\d+|sp)\s*=(?!=)', s):
                regs.pop(rm.group(1), None)
            return line

        # Handle lwc1: fN = lean_lwc1[_p](...);
        if s.startswith('f') and '=' in s:
            lhs, rhs = s.split('=', 1)
            lhs_s = lhs.strip()
            rhs_s = rhs.strip().rstrip(';')
            ml = _RE_LOAD_CALL.match(rhs_s)
            if ml and ml.group(1) == 'lwc1':
                ea = _resolve_load_ea('lwc1', bool(ml.group(2)), ml.group(3), regs, ptrs)
                if ea is not None:
                    val = rmap.read_const(ea, 4, 4)
                    if val is not None:
                        if emit_fold:
                            stats['rodata_folded'] += 1
                            stats['rodata_lwc1'] += 1
                            indent = line[:len(line) - len(line.lstrip())]
                            return f'{indent}{lhs_s} = lean_u2f(0x{val:08X}u);'
            return line

        mr = _RE_REG_ASSIGN.match(s)
        if mr:
            dst, rhs = mr.groups()
            ml = _RE_LOAD_CALL.match(rhs.strip())
            if ml:
                kind, is_p, arg = ml.groups()
                width_align = {'lw': (4, 4), 'lh': (2, 2), 'lhu': (2, 2), 'lb': (1, 1), 'lbu': (1, 1)}.get(kind)
                if width_align is not None:
                    w, al = width_align
                    ea = _resolve_load_ea(kind, bool(is_p), arg, regs, ptrs)
                    if ea is not None:
                        val = rmap.read_const(ea, w, al)
                        if val is not None:
                            if kind == 'lh' and (val & 0x8000):
                                val = (val | 0xFFFF0000) & 0xFFFFFFFF
                            elif kind == 'lb' and (val & 0x80):
                                val = (val | 0xFFFFFF00) & 0xFFFFFFFF
                            regs[dst] = val
                            if emit_fold:
                                stats['rodata_folded'] += 1
                                stats['rodata_' + kind] += 1
                                indent = line[:len(line) - len(line.lstrip())]
                                return f'{indent}{dst} = 0x{val:08X}u;'
                            return line
            val = _eval_int_expr(rhs, regs)
            if val is not None:
                regs[dst] = val
            else:
                regs.pop(dst, None)
            return line

        return line

    preds = collections.defaultdict(list)
    for bid, _bl, succs in blocks:
        for sc in succs:
            preds[sc].append(bid)

    in_state = {}
    out_state = {}
    in_state[0] = ({}, {})
    work = collections.deque([0])
    in_work = {0}

    def meet_dicts(dlist):
        if not dlist:
            return {}
        common = dict(dlist[0])
        for d in dlist[1:]:
            for k in list(common.keys()):
                if d.get(k) != common[k]:
                    del common[k]
        return common

    while work:
        bid = work.popleft()
        in_work.discard(bid)
        if bid != 0:
            visited_preds = [out_state[p] for p in preds[bid] if p in out_state]
            if not visited_preds:
                continue
            in_state[bid] = (
                meet_dicts([vp[0] for vp in visited_preds]),
                meet_dicts([vp[1] for vp in visited_preds]),
            )
        regs = dict(in_state[bid][0])
        ptrs = dict(in_state[bid][1])
        for lidx in blocks[bid][1]:
            step_stmt(lines[lidx], regs, ptrs, False)
        new_out = (regs, ptrs)
        if out_state.get(bid) != new_out:
            out_state[bid] = new_out
            for sc in blocks[bid][2]:
                if sc not in in_work:
                    work.append(sc)
                    in_work.add(sc)

    out_lines = list(lines)
    for bid, b_lines, _succs in blocks:
        if bid not in in_state:
            continue
        regs = dict(in_state[bid][0])
        ptrs = dict(in_state[bid][1])
        for lidx in b_lines:
            out_lines[lidx] = step_stmt(lines[lidx], regs, ptrs, True)
    return out_lines

class Emitter:
    def __init__(self, P, L, profile):
        self.P = P; self.L = L; self.profile = profile
        self.stats = collections.Counter()
        self.fallbacks = []
        self.no_vfpu_fast = False
        self.no_alias = False
        self.rodata = None
        self.vfpu_forms = collections.Counter(); self.vfpu_generic = collections.Counter()
        self.vfpu_issues = []
        self.yield_set = {int(x, 0) for x in profile.get('yield', [])}
        self.hooks = {}
        for k, v in profile.get('hooks', {}).items():
            self.hooks[int(k, 0)] = v

    # ------------------------------------------------------------------ hooks
    HOOKS = {
        'memcpy': ('LEAN_HOOK_MEMCPY', 'lean_hook_memcpy', (4, 5, 6), [analysis.V0]),
        'memset': ('LEAN_HOOK_MEMSET', 'lean_hook_memset', (4, 5, 6), [analysis.V0]),
        'strcmp': ('LEAN_HOOK_STRCMP', 'lean_hook_strcmp', (4, 5), [analysis.V0]),
        'strlen': ('LEAN_HOOK_STRLEN', 'lean_hook_strlen', (4,), [analysis.V0]),
        'strcpy': ('LEAN_HOOK_STRCPY', 'lean_hook_strcpy', (4, 5), [analysis.V0]),
        'memzero_check': ('LEAN_HOOK_MEMZERO_CHECK', 'lean_hook_memzero_check', (4, 5), [analysis.V0]),
        'highbit9': ('LEAN_HOOK_HIGHBIT9', 'lean_hook_highbit9', (4,), [analysis.V0]),
        # soft-double / 64-bit integer division (libgcc)
        'adddf3': ('LEAN_HOOK_SOFTFP', 'lean_hook_adddf3', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'subdf3': ('LEAN_HOOK_SOFTFP', 'lean_hook_subdf3', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'muldf3': ('LEAN_HOOK_SOFTFP', 'lean_hook_muldf3', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'divdf3': ('LEAN_HOOK_SOFTFP', 'lean_hook_divdf3', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'extendsfdf2': ('LEAN_HOOK_SOFTFP', 'lean_hook_extendsfdf2', (F(12),), [analysis.V0, analysis.V1]),
        'truncdfsf2': ('LEAN_HOOK_SOFTFP', 'lean_hook_truncdfsf2_pk', (4, 5), [analysis.V0, analysis.F0]),
        'floatsidf': ('LEAN_HOOK_SOFTFP', 'lean_hook_floatsidf', (4,), [analysis.V0, analysis.V1]),
        'negdf2': ('LEAN_HOOK_SOFTFP', 'lean_hook_negdf2', (4, 5), [analysis.V0, analysis.V1]),
        'fixdfsi': ('LEAN_HOOK_SOFTFP', 'lean_hook_fixdfsi', (4, 5), [analysis.V0]),
        'cmpdf2': ('LEAN_HOOK_SOFTFP', 'lean_hook_cmpdf2_ge', (4, 5, 6, 7), [analysis.V0]),
        'gtdf2': ('LEAN_HOOK_SOFTFP', 'lean_hook_gtdf2', (4, 5, 6, 7), [analysis.V0]),
        'udivdi3': ('LEAN_HOOK_SOFTFP', 'lean_hook_udivdi3', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'divdi3': ('LEAN_HOOK_SOFTFP', 'lean_hook_divdi3', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        # native libm
        'sqrtf': ('LEAN_HOOK_LIBM', 'lean_hook_sqrtf_pk', (F(12),), [analysis.V0, analysis.F0]),
        'cosf': ('LEAN_HOOK_LIBM', 'lean_hook_cosf_pk', (F(12),), [analysis.V0, analysis.F0]),
        'sinf': ('LEAN_HOOK_LIBM', 'lean_hook_sinf', (F(12),), [analysis.F0]),
        'tanf': ('LEAN_HOOK_LIBM', 'lean_hook_tanf', (F(12),), [analysis.F0]),
        'fabsf': ('LEAN_HOOK_LIBM', 'lean_hook_fabsf', (F(12),), [analysis.F0]),
        'atan2f': ('LEAN_HOOK_LIBM', 'lean_hook_atan2f_pk', (F(12), F(13)), [analysis.V0, analysis.F0]),
        'atanf': ('LEAN_HOOK_LIBM', 'lean_hook_atanf', (F(12),), [analysis.F0]),
        'logf': ('LEAN_HOOK_LIBM', 'lean_hook_logf', (F(12),), [analysis.F0]),
        'powf': ('LEAN_HOOK_LIBM', 'lean_hook_powf', (F(12), F(13)), [analysis.F0]),
        'acosf': ('LEAN_HOOK_LIBM', 'lean_hook_acosf', (F(12),), [analysis.F0]),
        'asinf': ('LEAN_HOOK_LIBM', 'lean_hook_asinf_pk', (F(12),), [analysis.V0, analysis.F0]),
        'floorf': ('LEAN_HOOK_LIBM', 'lean_hook_floorf', (F(12),), [analysis.F0]),
        'fabs': ('LEAN_HOOK_LIBM', 'lean_hook_fabs', (4, 5), [analysis.V0, analysis.V1]),
        'sqrt': ('LEAN_HOOK_LIBM', 'lean_hook_sqrt', (4, 5), [analysis.V0, analysis.V1]),
        'pow': ('LEAN_HOOK_LIBM', 'lean_hook_pow', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'log': ('LEAN_HOOK_LIBM', 'lean_hook_log', (4, 5), [analysis.V0, analysis.V1]),
        'exp': ('LEAN_HOOK_LIBM', 'lean_hook_exp', (4, 5), [analysis.V0, analysis.V1]),
        'acos': ('LEAN_HOOK_LIBM', 'lean_hook_acos', (4, 5), [analysis.V0, analysis.V1]),
        'asin': ('LEAN_HOOK_LIBM', 'lean_hook_asin', (4, 5), [analysis.V0, analysis.V1]),
        'fmod': ('LEAN_HOOK_LIBM', 'lean_hook_fmod', (4, 5, 6, 7), [analysis.V0, analysis.V1]),
        'floor': ('LEAN_HOOK_LIBM', 'lean_hook_floor', (4, 5), [analysis.V0, analysis.V1]),
    }

    def hook_prologue(self, fg):
        h = self.hooks.get(fg.e)
        if not h or not h.get('enabled', True): return []
        entry = self.HOOKS[h['name']]
        flag, fn, regs = entry[:3]
        expected_ret = entry[3] if len(entry) > 3 else [analysis.V0]
        if not fg.typed or fg.rs_ret != expected_ret:
            raise SystemExit('hook %s at %08x: expected typed return %s, got %s' % (
                h['name'], fg.e, [abi.reg_name(r) for r in expected_ret],
                [abi.reg_name(r) for r in fg.rs_ret] if fg.typed else 'regfile'))
        for r in regs:
            if r not in fg.ps: raise SystemExit('hook %s at %08x: parameter %s missing from the signature' % (h['name'], fg.e, abi.reg_name(r)))
        for r in regs: fg.R(r)
        for r in fg.rs_ret: fg.R(r)
        self.stats['hooks'] += 1
        return ['if (LEAN_LIKELY(!(g_lean_hook_off & %s))) return %s(%s);' % (flag, fn, ', '.join(abi.reg_name(r) for r in regs))]

    # ------------------------------------------------------------------ one function
    def function(self, e):
        s = self.P.S[e]
        fg = emit.FuncGen(self, e)
        lines = fg.gen()
        if self.rodata is not None:
            lines = fold_rodata_lines(lines, self.rodata, self.stats)
        if fg.has_vfpu:
            for pc, kind, st in fg.vissues: self.vfpu_issues.append(dict(func=e, pc=pc, kind=kind, state=[None if x is None else x for x in st]))
        info = dict(addr=e, size=s.size, form='typed' if s.typed else 'regfile', at=bool(s.at), reasons=list(s.why),
                    hook=self.hooks.get(e, {}).get('name') if self.hooks.get(e, {}).get('enabled', True) else None,
                    stmts=sum(1 for l in lines if l.strip()))
        if fg.has_vfpu: info['vfpu'] = dict(fast=fg.vf_fast, generic=fg.vf_gen)
        if s.typed:
            info['signature'] = abi.signature(s, self.L)
            info['params'] = [reg_name(r) for r in params(s)]
            info['returns'] = [reg_name(r) for r in rset(self.L, s)]
            info['thunk'] = self.thunk(e)
        else:
            info['signature'] = 'void t_%08X()' % e
            info['params'] = [reg_name(r) for r in analysis.regs_in(s.A | s.Aw)]
            info['returns'] = [reg_name(r) for r in analysis.regs_in(self.L.rp(s)) if r < 67 and r not in (SP,)]
            info['regfile_loads'] = [reg_name(r) for r in fg.load_regs]
            info['regfile_stores'] = [reg_name(r) for r in fg.store_regs]
        return lines, info, fg

    def thunk(self, e):
        s = self.P.S[e]
        ps = params(s)
        args = ', '.join(cpu_ref(r) if not abi.is_fp(r) else cpu_ref(r) for r in ps)
        call = 'f_%08X(%s)' % (e, args)
        rr = rset(self.L, s)
        n = len(rr)
        out = ['void t_%08X() {' % e]
        if n == 0: out.append('  %s;' % call)
        elif n == 1:
            r = rr[0]
            out.append('  %s = %s;' % (cpu_ref(r), call))
        elif n == 2:
            out.append('  const uint64_t rv = %s;' % call)
            for i, r in enumerate(rr):
                x = 'lean_%s(rv)' % ('lo' if i == 0 else 'hi')
                out.append('  %s = %s;' % (cpu_ref(r), 'lean_u2f(%s)' % x if abi.is_fp(r) else x))
        else:
            out.append('  const lean_r3 rv = %s;' % call)
            out.append('  g_cpu.gpr[2] = lean_lo(rv.a); g_cpu.gpr[3] = lean_hi(rv.a); g_cpu.fpr[0] = lean_u2f(rv.b);')
        out.append('}')
        return '\n'.join(out)

def load_synth(path):
    """--synth FILE.py: FILE defines build() -> (SynthImage, profile dict); the focused tests use this instead of the game image"""
    import importlib.util
    spec = importlib.util.spec_from_file_location('synth_case', path)
    mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
    return mod.build()

def load_analysis(args, profile):
    if args.analysis and os.path.exists(args.analysis):
        t0 = time.time()
        P, L = pickle.load(open(args.analysis, 'rb'))
        print('loaded analysis %.1fs' % (time.time() - t0), file=sys.stderr)
        return P, L
    t0 = time.time()
    prog = pipeline.discover_program(profile, verbose=True, im=getattr(args, 'synth_image', None))
    print('discovery %.1fs: %d functions' % (time.time() - t0, len(prog.funcs)), file=sys.stderr)
    P, L = pipeline.analyze(prog, profile, verbose=True)
    if args.analysis:
        pickle.dump((P, L), open(args.analysis, 'wb'), protocol=4)
    return P, L

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--profile', default=os.path.join(HERE, 'infected_profile.json'))
    ap.add_argument('--out', required=True)
    ap.add_argument('--analysis', help='pickle cache of the solved analysis (speeds up emitter development)')
    ap.add_argument('--words-per-tu', type=int, default=9000)
    ap.add_argument('--only', help='comma separated function addresses (debugging)')
    ap.add_argument('--no-hooks', action='store_true')
    ap.add_argument('--synth', help='python file with build() -> (SynthImage, profile): generate for a synthetic image (focused tests)')
    ap.add_argument('--no-vfpu-fast', action='store_true', help='lower every VFPU instruction through the generic lean_vf:: helpers')
    ap.add_argument('--no-alias', action='store_true', help='compute the masked host address of every memory access separately (no shared base pointer per register)')
    ap.add_argument('--fold-rodata', action='store_true', help='fold constant loads from immutable ELF .rodata/.rodata.cst* sections (excluding writable/relocated ranges)')
    args = ap.parse_args()
    profile = pipeline.load_profile(args.profile)
    args.synth_image = None
    if args.synth:
        args.synth_image, profile = load_synth(args.synth)
    if args.no_hooks: profile['hooks'] = {}
    P, L = load_analysis(args, profile)
    os.makedirs(args.out, exist_ok=True)
    if args.synth_image is not None:
        with open(os.path.join(args.out, 'synth.bin'), 'wb') as fh: fh.write(args.synth_image.img)
    E = Emitter(P, L, profile)
    E.no_vfpu_fast = args.no_vfpu_fast
    E.no_alias = args.no_alias
    if args.fold_rodata:
        boot_path = None if args.synth else os.environ.get('LEAN_BOOT', 'BOOT.BIN')
        E.rodata = RodataMap(P.im, boot_path=boot_path)
    entries = sorted(P.S)
    if args.only:
        want = {int(x, 0) for x in args.only.split(',')}
        entries = [e for e in entries if e in want]
    t0 = time.time()
    tus = []; cur = []; cur_words = 0
    manifest = []
    decls = []
    tu_of = {}
    for n, e in enumerate(entries):
        lines, info, fg = E.function(e)
        s = P.S[e]
        if s.typed:
            decls.append(abi.signature(s, L) + ';')
            decls.append('void t_%08X();' % e)
        else:
            decls.append('void t_%08X();' % e)
        text = '\n'.join(lines) + '\n'
        if s.typed: text += info.pop('thunk') + '\n'
        cur.append(text); cur_words += max(s.size, 1)
        info['tu'] = len(tus)
        manifest.append(info)
        if cur_words >= args.words_per_tu:
            tus.append(cur); cur = []; cur_words = 0
        if (n + 1) % 1000 == 0: print('  emitted %d/%d  %.1fs' % (n + 1, len(entries), time.time() - t0), file=sys.stderr)
    if cur: tus.append(cur)
    # fix tu index of the last chunk
    # (info['tu'] was assigned before the chunk closed: recompute from sizes)
    idx = 0; acc = 0
    for info in manifest:
        info['tu'] = idx
        acc += max(info['size'], 1)
        if acc >= args.words_per_tu: idx += 1; acc = 0
    hdr = ['// generated by recomp/lean_gen.py - do not edit', '#pragma once', '#include "lean_abi.h"', '']
    with wopen(os.path.join(args.out, 'lean_decls.h')) as fh: fh.write('\n'.join(hdr + decls) + '\n')
    for i, chunk in enumerate(tus):
        with wopen(os.path.join(args.out, 'lean_%03d.cpp' % i)) as fh:
            fh.write('// generated by recomp/lean_gen.py - do not edit\n#include "lean_decls.h"\n\n')
            fh.write('\n'.join(chunk))
    write_table(args.out, P, entries)
    write_test_meta(args.out, P, L, entries)
    with wopen(os.path.join(args.out, 'manifest.json')) as fh:
        json.dump(dict(functions=manifest, fallbacks=[dict(caller=hex(a), target=hex(b), reason=r) for a, b, r in E.fallbacks],
                       summary=summarize(P, manifest, entries, E), stats=dict(E.stats), vfpu=dict(fast_forms=dict(E.vfpu_forms), generic_kinds=dict(E.vfpu_generic),
                       impure_sites=E.vfpu_issues)), fh, indent=0)
    report(P, L, manifest, E, tus, entries)

def summarize(P, manifest, entries, E):
    """coverage numbers and the unclaimed words of the code range (null table slots: the runtime interprets those)"""
    claimed = sorted((m['addr'], m['addr'] + 4 * m['size']) for m in manifest)
    gaps = []; cur = BASE
    for a, b in claimed:
        if a > cur: gaps.append((cur, a))
        cur = max(cur, b)
    if cur < P.im.stub_end: gaps.append((cur, P.im.stub_end))
    c = collections.Counter(); w = collections.Counter()
    for m in manifest:
        c[m['form']] += 1; w[m['form']] += m['size']
    return dict(functions=len(manifest), typed=c['typed'], regfile=c['regfile'], fallback=len(E.fallbacks),
                words_typed=w['typed'], words_regfile=w['regfile'],
                code_range=[hex(BASE), hex(P.im.stub_end)], table_slots=(P.im.stub_end - BASE) // 4, table_slots_non_null=len(entries),
                unclaimed_words=sum((b - a) // 4 for a, b in gaps), unclaimed_ranges=[[hex(a), hex(b)] for a, b in gaps[:200]],
                unclaimed_ranges_total=len(gaps))

class wopen:
    """write a generated file only when its content changed (keeps timestamps, so incremental builds stay incremental)"""
    def __init__(self, path): self.path = path; self.buf = io.StringIO()
    def write(self, s): return self.buf.write(s)
    def __enter__(self): return self
    def __exit__(self, *a): self.close()
    def close(self):
        txt = self.buf.getvalue()
        try:
            with open(self.path) as f:
                if f.read() == txt: return
        except OSError:
            pass
        with open(self.path, 'w') as f: f.write(txt)

def write_table(out, P, entries):
    words = (P.im.stub_end - BASE) // 4
    ent = {((e - BASE) >> 2): e for e in entries}
    with wopen(os.path.join(out, 'lean_table.cpp')) as fh:
        fh.write('// generated by recomp/lean_gen.py - do not edit\n#include "lean_decls.h"\n#include <stdlib.h>\n#include <string.h>\n\n')
        fh.write('extern "C" {\nconst uint32_t g_lean_entry_count = %du;\n' % words)
        fh.write('uint32_t g_lean_hook_off = 0;\n')
        fh.write('void lean_init_hooks_from_env(void) {\n  const char* v = getenv("LEAN_NO_HOOKS");\n  if (!v) return;\n'
                 '  if (strstr(v, "memcpy") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_MEMCPY;\n'
                 '  if (strstr(v, "memset") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_MEMSET;\n'
                 '  if (strstr(v, "strcmp") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_STRCMP;\n'
                 '  if (strstr(v, "strlen") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_STRLEN;\n'
                 '  if (strstr(v, "strcpy") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_STRCPY;\n'
                 '  if (strstr(v, "memzero_check") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_MEMZERO_CHECK;\n'
                 '  if (strstr(v, "highbit9") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_HIGHBIT9;\n'
                 '  if (strstr(v, "softfp") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_SOFTFP;\n'
                 '  if (strstr(v, "libm") || strstr(v, "all")) g_lean_hook_off |= LEAN_HOOK_LIBM;\n}\n')
        fh.write('void (*const g_lean_entry[%d])() = {\n' % words)
        row = []
        for i in range(words):
            row.append('t_%08X' % ent[i] if i in ent else '0')
            if len(row) == 16:
                fh.write(','.join(row) + ',\n'); row = []
        if row: fh.write(','.join(row) + ',\n')
        fh.write('};\n}\n')

def write_test_meta(out, P, L, entries):
    """rows for the differential harness (recomp/tests): not part of the runtime libraries"""
    from leangen.analysis import regs_in
    with wopen(os.path.join(out, 'lean_test_meta.inc')) as fh:
        fh.write('// generated by recomp/lean_gen.py - do not edit\n')
        fh.write('// addr, form (0 typed, 1 regfile), returned gpr mask, returned fpr mask, address-taken, size in words,\n')
        fh.write('// strongly demanded gpr / fpr masks (v0, v1, f0 are junk pass-through where only forced by jalr read-back),\n')
        fh.write('// parameter gpr / fpr masks (everything else is not part of the calling contract)\n')
        strong = L.strong_rp()
        fh.write('static const uint32_t kCodeBegin = 0x%08XU, kCodeEnd = 0x%08XU;      // guest code: a store here is self-modifying code\n' % (P.im.base, P.im.stub_end))
        fh.write('static const uint32_t kGp = 0x%08XU;      // the constant $gp of the module\n' % P.im.gp)
        fh.write('static const TestRow kRows[] = {\n')
        for e in entries:
            s = P.S[e]
            if s.typed: rr = [r for r in rset(L, s)]
            else: rr = [r for r in regs_in(L.rp(s)) if r < 64 and r != SP]
            gm = sum(1 << r for r in rr if r < 32); fm = sum(1 << (r - 32) for r in rr if 32 <= r < 64)
            st = strong[e]
            sgm = (gm & ~0xC) | sum(1 << r for r in (2, 3) if st >> r & 1)
            sfm = (fm & ~1) | (1 if st >> 32 & 1 else 0)
            ps = params(s) if s.typed else [r for r in regs_in(s.A | s.Aw) if r != SP]
            pgm = sum(1 << r for r in ps if r < 32); pfm = sum(1 << (r - 32) for r in ps if 32 <= r < 64)
            fh.write('{0x%08XU,%d,0x%XU,0x%XU,%d,%d,0x%XU,0x%XU,0x%XU,0x%XU},\n' % (e, 0 if s.typed else 1, gm, fm, 1 if s.at else 0, s.size, sgm, sfm, pgm, pfm))
        fh.write('};\n')
        # per import: the arity every call site really defines (min over sites) -- the fake HLE of the harness hashes
        # only those arguments, because a site that defines fewer registers than the stub's widest site leaves the
        # rest undefined (the oracle sees junk there, lean code sees 0)
        from leangen.live import run_len
        from leangen.analysis import ARG_GPR, ARG_FPR
        amin = {}
        for e, s in P.S.items():
            fl = L.fl[e]
            if not fl.has_call_sites: continue
            md = fl.md if fl.md is not None else fl.compute_md(L.callee_defs)
            A, Aw, _li, _md = L.liveness(e)
            for nd in s.f.nodes:
                if nd.kind in ('cont', 'tail') and nd.tgt in P.imports:
                    have = md[nd.id] or 0          # defined by instructions of this function (parameters may carry junk)
                    ng, nf = run_len(have, ARG_GPR), run_len(have, ARG_FPR)
                    o = amin.get(nd.tgt)
                    amin[nd.tgt] = (ng, nf) if o is None else (min(o[0], ng), min(o[1], nf))
        fh.write('// stub, gpr args marshalled (widest site), fpr args marshalled, gpr args defined at every site, fpr likewise\n')
        fh.write('static const StubRow kStubs[] = {\n')
        for stub in sorted(P.imports):
            ar = L.ar.get(stub, 0)
            ng = sum(1 for i in range(4, 12) if ar >> i & 1)
            nf = sum(1 for i in range(12, 20) if ar >> (32 + i) & 1)
            mg, mf = amin.get(stub, (0, 0))
            fh.write('{0x%08XU,%d,%d,%d,%d},\n' % (stub, ng, nf, min(mg, ng), min(mf, nf)))
        fh.write('};\n')

def report(P, L, manifest, E, tus, entries):
    tot = sum(m['size'] for m in manifest)
    c = collections.Counter(); w = collections.Counter()
    for m in manifest:
        c[m['form']] += 1; w[m['form']] += m['size']
    print('functions: %d  typed %d  regfile %d  fallback %d' % (len(manifest), c['typed'], c['regfile'], len(E.fallbacks)), file=sys.stderr)
    print('guest words claimed: %d (typed %d, regfile %d)' % (tot, w['typed'], w['regfile']), file=sys.stderr)
    print('table slots non-null: %d of %d' % (len(entries), (P.im.stub_end - BASE) // 4), file=sys.stderr)
    print('translation units: %d  statements: %d' % (len(tus), sum(m['stmts'] for m in manifest)), file=sys.stderr)
    print('stats:', dict(E.stats), file=sys.stderr)

if __name__ == '__main__':
    main()
