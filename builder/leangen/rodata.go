// rodata.go mirrors the --fold-rodata pass of recomp/lean_gen.py (RodataMap and fold_rodata_lines):
// folds constant loads from immutable ELF .rodata/.rodata.cst*/.rodata.str* sections while excluding
// writable sections and relocated words (including R_MIPS_32 vtable slots).
package leangen

import (
	"encoding/binary"
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

const shfWrite = 0x1

type rodataRange struct {
	lo, hi uint32
}

// RodataMap holds immutable ELF .rodata/.rodata.cst*/.rodata.str* ranges, excluding writable sections and relocatable words.
type RodataMap struct {
	base       uint32
	img        []byte
	ranges     []rodataRange
	relocWords map[uint32]struct{}
}

// NewRodataMap builds a RodataMap from a loaded PRX Image.
func NewRodataMap(im *Image) *RodataMap {
	if im == nil {
		return &RodataMap{}
	}
	rm := &RodataMap{
		base:       im.Base,
		img:        im.img,
		relocWords: make(map[uint32]struct{}, len(im.Relocs)),
	}
	if len(im.sections) == 0 {
		return rm
	}
	writableNames := make(map[string]bool)
	for i := range im.sections {
		s := &im.sections[i]
		if s.flags&shfWrite != 0 {
			writableNames[s.name] = true
		}
	}
	imgEnd := uint64(im.Base) + uint64(len(im.img))
	for i := range im.sections {
		s := &im.sections[i]
		if s.typ != 1 || s.size == 0 {
			continue
		}
		if writableNames[s.name] {
			continue
		}
		if !(s.name == ".rodata" || strings.HasPrefix(s.name, ".rodata.cst") || strings.HasPrefix(s.name, ".rodata.str")) {
			continue
		}
		va0 := uint64(im.Base) + uint64(s.addr)
		va1 := va0 + uint64(s.size)
		if va0 < uint64(im.Base) || va1 > imgEnd {
			continue
		}
		rm.ranges = append(rm.ranges, rodataRange{lo: uint32(va0), hi: uint32(va1)})
	}
	sort.Slice(rm.ranges, func(i, j int) bool {
		if rm.ranges[i].lo != rm.ranges[j].lo {
			return rm.ranges[i].lo < rm.ranges[j].lo
		}
		return rm.ranges[i].hi < rm.ranges[j].hi
	})
	for _, r := range im.Relocs {
		rm.relocWords[r.Addr&^3] = struct{}{}
	}
	return rm
}

// ReadConst reads an aligned constant of width (1, 2, or 4 bytes) from an immutable, non-relocated .rodata address.
func (rm *RodataMap) ReadConst(ea, width, alignReq uint32) (uint32, bool) {
	if rm == nil || len(rm.ranges) == 0 {
		return 0, false
	}
	if alignReq > 1 && (ea&(alignReq-1)) != 0 {
		return 0, false
	}
	if width != 1 && width != 2 && width != 4 {
		return 0, false
	}
	eaEnd := uint64(ea) + uint64(width)
	ok := false
	for _, r := range rm.ranges {
		if r.lo <= ea && eaEnd <= uint64(r.hi) {
			ok = true
			break
		}
	}
	if !ok {
		return 0, false
	}
	for b := uint32(0); b < width; b++ {
		if _, rel := rm.relocWords[(ea+b)&^3]; rel {
			return 0, false
		}
	}
	if ea < rm.base {
		return 0, false
	}
	off := uint64(ea - rm.base)
	if off+uint64(width) > uint64(len(rm.img)) {
		return 0, false
	}
	switch width {
	case 4:
		return binary.LittleEndian.Uint32(rm.img[off:]), true
	case 2:
		return uint32(binary.LittleEndian.Uint16(rm.img[off:])), true
	case 1:
		return uint32(rm.img[off]), true
	}
	return 0, false
}

var (
	reFoldLabel         = regexp.MustCompile(`^(L\d+|L_ret):;$`)
	reFoldGoto          = regexp.MustCompile(`^goto\s+(L\d+|L_ret);$`)
	reFoldIfGoto        = regexp.MustCompile(`^if\s*\(.+\)\s*goto\s+(L\d+|L_ret);$`)
	reFoldSwitchGoto    = regexp.MustCompile(`goto\s+(L\d+|L_ret);`)
	reFoldReg           = regexp.MustCompile(`^(r\d+|sp)$`)
	reFoldInt           = regexp.MustCompile(`^(0[xX][0-9A-Fa-f]+|\d+)[uU]?$`)
	reFoldAliasAssign   = regexp.MustCompile(`^(?:uint8_t\*\s+const\s+)?(b\d+)\s*=\s*g_ram\s*\+\s*\((r\d+|sp)\s*&\s*LEAN_MASK\);$`)
	reFoldRegAssign     = regexp.MustCompile(`^(r\d+|sp)\s*=\s*(.+);$`)
	reFoldRegAssignStmt = regexp.MustCompile(`\b(r\d+|sp)\s*=`)
	reFoldLoadCall      = regexp.MustCompile(`^lean_(lw|lh|lhu|lb|lbu|lwc1)(_p)?\((.+)\)$`)
	reFoldPtrOff        = regexp.MustCompile(`^(b\d+)(?:\s*([+-])\s*(\d+))?$`)
)

var evalBinOps = []string{" | ", " ^ ", " & ", " + ", " - ", " << ", " >> "}

func evalIntExpr(expr string, regs map[string]uint32) (uint32, bool) {
	s := strings.TrimSpace(expr)
	for len(s) >= 2 && s[0] == '(' && s[len(s)-1] == ')' {
		depth := 0
		wrapped := true
		for i := 0; i < len(s); i++ {
			switch s[i] {
			case '(':
				depth++
			case ')':
				depth--
				if depth == 0 && i != len(s)-1 {
					wrapped = false
				}
			}
			if !wrapped {
				break
			}
		}
		if wrapped && depth == 0 {
			s = strings.TrimSpace(s[1 : len(s)-1])
		} else {
			break
		}
	}

	if m := reFoldInt.FindStringSubmatch(s); m != nil {
		num := m[1]
		base := 10
		if strings.HasPrefix(num, "0x") || strings.HasPrefix(num, "0X") {
			num = num[2:]
			base = 16
		}
		v, err := strconv.ParseUint(num, base, 64)
		if err != nil {
			return 0, false
		}
		return uint32(v), true
	}
	if reFoldReg.MatchString(s) {
		v, ok := regs[s]
		return v, ok
	}
	if strings.HasPrefix(s, "~") {
		v, ok := evalIntExpr(s[1:], regs)
		if !ok {
			return 0, false
		}
		return ^v, true
	}
	if strings.HasPrefix(s, "(int32_t)") {
		return evalIntExpr(s[9:], regs)
	}

	for _, op := range evalBinOps {
		depth := 0
		n := len(s)
		for i := 0; i < n; i++ {
			switch s[i] {
			case '(':
				depth++
			case ')':
				depth--
			default:
				if depth == 0 && strings.HasPrefix(s[i:], op) {
					a, okA := evalIntExpr(s[:i], regs)
					b, okB := evalIntExpr(s[i+len(op):], regs)
					if !okA || !okB {
						return 0, false
					}
					switch op {
					case " + ":
						return a + b, true
					case " - ":
						return a - b, true
					case " | ":
						return a | b, true
					case " & ":
						return a & b, true
					case " ^ ":
						return a ^ b, true
					case " << ":
						return a << (b & 31), true
					case " >> ":
						return a >> (b & 31), true
					}
				}
			}
		}
	}
	return 0, false
}

func resolveLoadEA(isP bool, arg string, regs, ptrs map[string]uint32) (uint32, bool) {
	if isP {
		m := reFoldPtrOff.FindStringSubmatch(strings.TrimSpace(arg))
		if m == nil {
			return 0, false
		}
		bname, sign, offS := m[1], m[2], m[3]
		base, ok := ptrs[bname]
		if !ok {
			return 0, false
		}
		var off uint32
		if offS != "" {
			v, err := strconv.ParseUint(offS, 10, 64)
			if err != nil {
				return 0, false
			}
			off = uint32(v)
		}
		if sign == "-" {
			return base - off, true
		}
		return base + off, true
	}
	return evalIntExpr(arg, regs)
}

type rodataBlock struct {
	bid   int
	lines []int
	succs []int
}

func foldRodataBlockCFG(lines []string) []rodataBlock {
	nLines := len(lines)
	if nLines <= 2 {
		return nil
	}
	labelToLine := make(map[string]int)
	for idx := 1; idx < nLines-1; idx++ {
		if m := reFoldLabel.FindStringSubmatch(strings.TrimSpace(lines[idx])); m != nil {
			labelToLine[m[1]] = idx
		}
	}

	starts := map[int]bool{1: true}
	for i := 1; i < nLines-1; {
		s := strings.TrimSpace(lines[i])
		if reFoldLabel.MatchString(s) {
			starts[i] = true
		} else if reFoldGoto.MatchString(s) || reFoldIfGoto.MatchString(s) || s == "return;" || strings.HasPrefix(s, "return ") || strings.HasPrefix(s, "pk_fatal(") {
			if i+1 < nLines-1 {
				starts[i+1] = true
			}
		} else if strings.HasPrefix(s, "switch (") {
			j := i + 1
			for j < nLines-1 && strings.TrimSpace(lines[j]) != "}" {
				j++
			}
			if j+1 < nLines-1 {
				starts[j+1] = true
			}
			i = j + 1
			continue
		}
		i++
	}

	sortedStarts := make([]int, 0, len(starts))
	for st := range starts {
		sortedStarts = append(sortedStarts, st)
	}
	sort.Ints(sortedStarts)
	startToBID := make(map[int]int, len(sortedStarts))
	for bid, st := range sortedStarts {
		startToBID[st] = bid
	}

	blocks := make([]rodataBlock, 0, len(sortedStarts))
	for bid, bstart := range sortedStarts {
		bend := nLines - 1
		if bid+1 < len(sortedStarts) {
			bend = sortedStarts[bid+1]
		}
		var bLines []int
		var succs []int
		term := false
		for idx := bstart; idx < bend; idx++ {
			s := strings.TrimSpace(lines[idx])
			if strings.HasPrefix(s, "switch (") {
				j := idx + 1
				for j < bend && strings.TrimSpace(lines[j]) != "}" {
					for _, mg := range reFoldSwitchGoto.FindAllStringSubmatch(lines[j], -1) {
						if tl, ok := labelToLine[mg[1]]; ok {
							if sb, ok2 := startToBID[tl]; ok2 {
								succs = append(succs, sb)
							}
						}
					}
					j++
				}
				end := j + 1
				if bend < end {
					end = bend
				}
				for k := idx; k < end; k++ {
					bLines = append(bLines, k)
				}
				term = true
				break
			}
			bLines = append(bLines, idx)
			if mg := reFoldGoto.FindStringSubmatch(s); mg != nil {
				if tl, ok := labelToLine[mg[1]]; ok {
					if sb, ok2 := startToBID[tl]; ok2 {
						succs = append(succs, sb)
					}
				}
				term = true
				break
			}
			if mig := reFoldIfGoto.FindStringSubmatch(s); mig != nil {
				if tl, ok := labelToLine[mig[1]]; ok {
					if sb, ok2 := startToBID[tl]; ok2 {
						succs = append(succs, sb)
					}
				}
				if bid+1 < len(sortedStarts) {
					succs = append(succs, bid+1)
				}
				term = true
				break
			}
			if s == "return;" || strings.HasPrefix(s, "return ") || strings.HasPrefix(s, "pk_fatal(") {
				term = true
				break
			}
		}
		if !term && bid+1 < len(sortedStarts) {
			succs = append(succs, bid+1)
		}
		uniq := make([]int, 0, len(succs))
		seen := make(map[int]bool, len(succs))
		for _, sc := range succs {
			if !seen[sc] {
				seen[sc] = true
				uniq = append(uniq, sc)
			}
		}
		blocks = append(blocks, rodataBlock{bid: bid, lines: bLines, succs: uniq})
	}
	return blocks
}

func loadWidthAlign(kind string) (uint32, uint32) {
	switch kind {
	case "lw":
		return 4, 4
	case "lh", "lhu":
		return 2, 2
	case "lb", "lbu":
		return 1, 1
	}
	return 0, 0
}

func cloneMapU32(m map[string]uint32) map[string]uint32 {
	out := make(map[string]uint32, len(m))
	for k, v := range m {
		out[k] = v
	}
	return out
}

func mapsEqualU32(a, b map[string]uint32) bool {
	if len(a) != len(b) {
		return false
	}
	for k, va := range a {
		if vb, ok := b[k]; !ok || vb != va {
			return false
		}
	}
	return true
}

func meetMapsU32(ms []map[string]uint32) map[string]uint32 {
	if len(ms) == 0 {
		return map[string]uint32{}
	}
	common := cloneMapU32(ms[0])
	for _, m := range ms[1:] {
		for k, v := range common {
			if mv, ok := m[k]; !ok || mv != v {
				delete(common, k)
			}
		}
	}
	return common
}

// FoldRodataLines rewrites constant loads from immutable .rodata ranges into immediate constants.
func FoldRodataLines(lines []string, rmap *RodataMap, stats *ordCounter) []string {
	if rmap == nil || len(rmap.ranges) == 0 || len(lines) <= 2 {
		return lines
	}
	blocks := foldRodataBlockCFG(lines)
	if len(blocks) == 0 {
		return lines
	}

	stepStmt := func(line string, regs, ptrs map[string]uint32, emitFold bool) string {
		s := strings.TrimSpace(line)
		if s == "" || reFoldLabel.MatchString(s) {
			return line
		}
		if ma := reFoldAliasAssign.FindStringSubmatch(s); ma != nil {
			bname, rname := ma[1], ma[2]
			if rv, ok := regs[rname]; ok {
				ptrs[bname] = rv
			} else {
				delete(ptrs, bname)
			}
			return line
		}

		// Multi-return unpack block or conditional move (`if (...) rD = ...;`): invalidate any assigned GPRs.
		if strings.HasPrefix(s, "{") || strings.HasPrefix(s, "if (") {
			for _, idx := range reFoldRegAssignStmt.FindAllStringSubmatchIndex(s, -1) {
				if idx[1] >= len(s) || s[idx[1]] != '=' {
					delete(regs, s[idx[2]:idx[3]])
				}
			}
			return line
		}

		// Handle lwc1: fN = lean_lwc1[_p](...);
		if strings.HasPrefix(s, "f") && strings.Contains(s, "=") {
			lhs, rhs, _ := strings.Cut(s, "=")
			lhsS := strings.TrimSpace(lhs)
			rhsS := strings.TrimRight(strings.TrimSpace(rhs), ";")
			if ml := reFoldLoadCall.FindStringSubmatch(rhsS); ml != nil && ml[1] == "lwc1" {
				if ea, ok := resolveLoadEA(ml[2] != "", ml[3], regs, ptrs); ok {
					if val, ok2 := rmap.ReadConst(ea, 4, 4); ok2 {
						if emitFold {
							if stats != nil {
								stats.add("rodata_folded")
								stats.add("rodata_lwc1")
							}
							indent := line[:len(line)-len(strings.TrimLeft(line, " \t\n\r\v\f"))]
							return fmt.Sprintf("%s%s = lean_u2f(0x%08Xu);", indent, lhsS, val)
						}
					}
				}
			}
			return line
		}

		if mr := reFoldRegAssign.FindStringSubmatch(s); mr != nil {
			dst, rhs := mr[1], mr[2]
			if ml := reFoldLoadCall.FindStringSubmatch(strings.TrimSpace(rhs)); ml != nil {
				kind, isP, arg := ml[1], ml[2] != "", ml[3]
				w, al := loadWidthAlign(kind)
				if w > 0 {
					if ea, ok := resolveLoadEA(isP, arg, regs, ptrs); ok {
						if val, ok2 := rmap.ReadConst(ea, w, al); ok2 {
							if kind == "lh" && (val&0x8000) != 0 {
								val |= 0xFFFF0000
							} else if kind == "lb" && (val&0x80) != 0 {
								val |= 0xFFFFFF00
							}
							regs[dst] = val
							if emitFold {
								if stats != nil {
									stats.add("rodata_folded")
									stats.add("rodata_" + kind)
								}
								indent := line[:len(line)-len(strings.TrimLeft(line, " \t\n\r\v\f"))]
								return fmt.Sprintf("%s%s = 0x%08Xu;", indent, dst, val)
							}
							return line
						}
					}
				}
			}
			if val, ok := evalIntExpr(rhs, regs); ok {
				regs[dst] = val
			} else {
				delete(regs, dst)
			}
			return line
		}

		return line
	}

	preds := make([][]int, len(blocks))
	for _, b := range blocks {
		for _, sc := range b.succs {
			preds[sc] = append(preds[sc], b.bid)
		}
	}

	type blockState struct {
		regs map[string]uint32
		ptrs map[string]uint32
	}
	inState := make([]blockState, len(blocks))
	inVisited := make([]bool, len(blocks))
	outState := make([]blockState, len(blocks))
	outVisited := make([]bool, len(blocks))
	inState[0] = blockState{regs: map[string]uint32{}, ptrs: map[string]uint32{}}
	inVisited[0] = true
	work := []int{0}
	inWork := make([]bool, len(blocks))
	inWork[0] = true

	for len(work) > 0 {
		bid := work[0]
		work = work[1:]
		inWork[bid] = false
		if bid != 0 {
			var pRegs, pPtrs []map[string]uint32
			for _, p := range preds[bid] {
				if outVisited[p] {
					pRegs = append(pRegs, outState[p].regs)
					pPtrs = append(pPtrs, outState[p].ptrs)
				}
			}
			if len(pRegs) == 0 {
				continue
			}
			inState[bid] = blockState{
				regs: meetMapsU32(pRegs),
				ptrs: meetMapsU32(pPtrs),
			}
			inVisited[bid] = true
		}
		regs := cloneMapU32(inState[bid].regs)
		ptrs := cloneMapU32(inState[bid].ptrs)
		for _, lidx := range blocks[bid].lines {
			stepStmt(lines[lidx], regs, ptrs, false)
		}
		if !outVisited[bid] || !mapsEqualU32(outState[bid].regs, regs) || !mapsEqualU32(outState[bid].ptrs, ptrs) {
			outState[bid] = blockState{regs: regs, ptrs: ptrs}
			outVisited[bid] = true
			for _, sc := range blocks[bid].succs {
				if !inWork[sc] {
					work = append(work, sc)
					inWork[sc] = true
				}
			}
		}
	}

	outLines := make([]string, len(lines))
	copy(outLines, lines)
	for bid := range blocks {
		if !inVisited[bid] {
			continue
		}
		regs := cloneMapU32(inState[bid].regs)
		ptrs := cloneMapU32(inState[bid].ptrs)
		for _, lidx := range blocks[bid].lines {
			outLines[lidx] = stepStmt(lines[lidx], regs, ptrs, true)
		}
	}
	return outLines
}
