package leangen

import (
	"encoding/binary"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/CBOC-Vita-Lab/infected-vita/builder/psp"
)

// synthPRXWithRodata builds a synthetic PSP PRX with .text, .rodata (immutable), .rodata.rw (SHF_WRITE),
// an optional R_MIPS_32 relocation section, .sceStub.text, and .rodata.sceModuleInfo.
func synthPRXWithRodata(words []uint32, rodataBytes []byte, rwRodataBytes []byte, relocWordOffsets []uint32) []byte {
	le := binary.LittleEndian
	textSize := 4 * len(words)
	stubAddr := textSize
	modAddr := stubAddr + 8
	roAddr := (modAddr + 52 + 3) &^ 3
	rwAddr := (roAddr + len(rodataBytes) + 3) &^ 3
	bodyLen := rwAddr + len(rwRodataBytes)

	names := []string{"", ".text", ".sceStub.text", ".rodata.sceModuleInfo", ".rodata", ".rodata.cst4", ".rel.rodata", ".shstrtab"}
	var strtab []byte
	nameOff := make([]uint32, len(names))
	for i, n := range names {
		nameOff[i] = uint32(len(strtab))
		strtab = append(strtab, n...)
		strtab = append(strtab, 0)
	}

	const ehdr, phdr, shdr = 52, 32, 40
	bodyOff := ehdr + phdr
	relOff := bodyOff + bodyLen
	relSize := len(relocWordOffsets) * 8
	strOff := relOff + relSize
	shOff := (strOff + len(strtab) + 3) &^ 3
	out := make([]byte, shOff+len(names)*shdr)

	copy(out, []byte{0x7F, 'E', 'L', 'F', 1, 1, 1})
	le.PutUint16(out[16:], 0xFFA0)
	le.PutUint16(out[18:], 8)
	le.PutUint32(out[28:], ehdr)
	le.PutUint32(out[32:], uint32(shOff))
	le.PutUint16(out[40:], ehdr)
	le.PutUint16(out[42:], phdr)
	le.PutUint16(out[44:], 1)
	le.PutUint16(out[46:], shdr)
	le.PutUint16(out[48:], uint16(len(names)))
	le.PutUint16(out[50:], uint16(len(names)-1))

	p := out[ehdr:]
	le.PutUint32(p[0:], 1)
	le.PutUint32(p[4:], uint32(bodyOff))
	le.PutUint32(p[16:], uint32(bodyLen))
	le.PutUint32(p[20:], uint32(bodyLen))

	for i, w := range words {
		le.PutUint32(out[bodyOff+4*i:], w)
	}
	copy(out[bodyOff+modAddr+4:], "synth")
	copy(out[bodyOff+roAddr:], rodataBytes)
	copy(out[bodyOff+rwAddr:], rwRodataBytes)
	for i, off := range relocWordOffsets {
		le.PutUint32(out[relOff+8*i:], uint32(roAddr)+off)
		le.PutUint32(out[relOff+8*i+4:], rMips32) // ps=0, ts=0, typ=R_MIPS_32
	}
	copy(out[strOff:], strtab)

	sh := func(i int, typ, flags, addr, off, size uint32) {
		s := out[shOff+i*shdr:]
		le.PutUint32(s[0:], nameOff[i])
		le.PutUint32(s[4:], typ)
		le.PutUint32(s[8:], flags)
		le.PutUint32(s[12:], addr)
		le.PutUint32(s[16:], off)
		le.PutUint32(s[20:], size)
	}
	sh(1, 1, 0x6, 0, uint32(bodyOff), uint32(textSize))
	sh(2, 1, 0x6, uint32(stubAddr), uint32(bodyOff+stubAddr), 8)
	sh(3, 1, 0x2, uint32(modAddr), uint32(bodyOff+modAddr), 52)
	sh(4, 1, 0x2, uint32(roAddr), uint32(bodyOff+roAddr), uint32(len(rodataBytes)))
	sh(5, 1, 0x3, uint32(rwAddr), uint32(bodyOff+rwAddr), uint32(len(rwRodataBytes))) // SHF_WRITE | SHF_ALLOC
	sh(6, 0x700000A0, 0, 0, uint32(relOff), uint32(relSize))
	sh(7, 3, 0, 0, uint32(strOff), uint32(len(strtab)))
	return out
}

func TestRodataMapAndReadConst(t *testing.T) {
	le := binary.LittleEndian
	ro := make([]byte, 16)
	le.PutUint32(ro[0:], 0x12345678)
	le.PutUint32(ro[4:], 0x3F800000) // 1.0f
	le.PutUint32(ro[8:], 0x08804000) // relocated vtable slot
	le.PutUint16(ro[12:], 0x8001)
	ro[14] = 0xFE
	ro[15] = 0x7F

	rw := make([]byte, 4)
	le.PutUint32(rw[0:], 0xAABBCCDD)

	boot := synthPRXWithRodata(synthWords, ro, rw, []uint32{8})
	img, err := psp.BuildImage(boot)
	if err != nil {
		t.Fatal(err)
	}
	im, err := NewImage(img, boot)
	if err != nil {
		t.Fatal(err)
	}
	rm := NewRodataMap(im)
	if len(rm.ranges) != 1 {
		t.Fatalf("expected 1 immutable .rodata range, got %d", len(rm.ranges))
	}
	roBase := rm.ranges[0].lo

	if v, ok := rm.ReadConst(roBase+0, 4, 4); !ok || v != 0x12345678 {
		t.Fatalf("lw roBase+0: got (%#x, %v)", v, ok)
	}
	if v, ok := rm.ReadConst(roBase+4, 4, 4); !ok || v != 0x3F800000 {
		t.Fatalf("lwc1 roBase+4: got (%#x, %v)", v, ok)
	}
	// Relocated word must NEVER be folded.
	if _, ok := rm.ReadConst(roBase+8, 4, 4); ok {
		t.Fatal("relocated R_MIPS_32 word at roBase+8 should not be readable")
	}
	if _, ok := rm.ReadConst(roBase+9, 1, 1); ok {
		t.Fatal("byte inside relocated word should not be readable")
	}
	// Unaligned word must fail.
	if _, ok := rm.ReadConst(roBase+2, 4, 4); ok {
		t.Fatal("unaligned 4-byte read should fail")
	}
	if v, ok := rm.ReadConst(roBase+12, 2, 2); !ok || v != 0x8001 {
		t.Fatalf("lh roBase+12: got (%#x, %v)", v, ok)
	}
	if v, ok := rm.ReadConst(roBase+14, 1, 1); !ok || v != 0xFE {
		t.Fatalf("lb roBase+14: got (%#x, %v)", v, ok)
	}
	// Writable .rodata.cst4 section must be excluded.
	rwBase := rm.ranges[0].hi
	if _, ok := rm.ReadConst(rwBase, 4, 4); ok {
		t.Fatal("writable section should not be readable")
	}
}

func TestFoldRodataLinesCFGAndSignExt(t *testing.T) {
	le := binary.LittleEndian
	ro := make([]byte, 16)
	le.PutUint32(ro[0:], 0x11223344)
	le.PutUint32(ro[4:], 0x40490FDB) // pi
	le.PutUint32(ro[8:], 0x08804000) // relocated slot
	le.PutUint16(ro[12:], 0xFFFE)    // -2
	ro[14] = 0x80                    // -128
	ro[15] = 0x7F                    // +127

	boot := synthPRXWithRodata(synthWords, ro, nil, []uint32{8})
	img, err := psp.BuildImage(boot)
	if err != nil {
		t.Fatal(err)
	}
	im, err := NewImage(img, boot)
	if err != nil {
		t.Fatal(err)
	}
	rm := NewRodataMap(im)
	roBase := rm.ranges[0].lo
	hi := (roBase + 0x8000) & 0xFFFF0000
	lo := int32(int16(roBase & 0xFFFF))

	var addrExpr string
	if lo >= 0 {
		addrExpr = "  r4 = (r4 + 0x" + strings.ToUpper(strconvFormatUint(uint64(lo))) + "u);"
	} else {
		addrExpr = "  r4 = (r4 - 0x" + strings.ToUpper(strconvFormatUint(uint64(-lo))) + "u);"
	}
	lines := []string{
		"void f_08804000(uint32_t r5) {",
		"  r4 = 0x" + strings.ToUpper(strconvFormatUint(uint64(hi))) + "u;",
		addrExpr,
		"  uint8_t* const b4 = g_ram + (r4 & LEAN_MASK);",
		"  r2 = lean_lw_p(b4);",
		"  f0 = lean_lwc1_p(b4 + 4);",
		"  r3 = lean_lw_p(b4 + 8);", // relocated -> must NOT fold
		"  r6 = lean_lh_p(b4 + 12);",
		"  r7 = lean_lhu_p(b4 + 12);",
		"  r8 = lean_lb_p(b4 + 14);",
		"  r9 = lean_lbu_p(b4 + 14);",
		"  if ((r5 != 0u)) goto L10;",
		"  r10 = r4;",
		"  goto L11;",
		"L10:;",
		"  r10 = 0x08804000u;",
		"L11:;",
		"  r11 = lean_lw(r10);", // disagreeing CFG paths -> must NOT fold
		"  if (r5) r4 = r5;",   // conditional move invalidates r4
		"  r12 = lean_lw(r4);", // invalidated -> must NOT fold
		"  return;",
		"}",
	}

	stats := newCounter()
	out := FoldRodataLines(lines, rm, stats)
	joined := strings.Join(out, "\n")

	for _, want := range []string{
		"  r2 = 0x11223344u;",
		"  f0 = lean_u2f(0x40490FDBu);",
		"  r3 = lean_lw_p(b4 + 8);",
		"  r6 = 0xFFFFFFFEu;",
		"  r7 = 0x0000FFFEu;",
		"  r8 = 0xFFFFFF80u;",
		"  r9 = 0x00000080u;",
		"  r11 = lean_lw(r10);",
		"  r12 = lean_lw(r4);",
	} {
		if !strings.Contains(joined, want) {
			t.Fatalf("expected %q in folded output:\n%s", want, joined)
		}
	}
	if stats.m["rodata_folded"] != 6 {
		t.Fatalf("expected 6 folded loads, got %d", stats.m["rodata_folded"])
	}
}

func strconvFormatUint(v uint64) string {
	const digits = "0123456789abcdef"
	if v == 0 {
		return "0"
	}
	var buf [16]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = digits[v&15]
		v >>= 4
	}
	return string(buf[i:])
}

func TestGenerateWithOptionsFoldRodata(t *testing.T) {
	le := binary.LittleEndian
	ro := make([]byte, 8)
	le.PutUint32(ro[0:], 0xCAFEBABE)
	le.PutUint32(ro[4:], 0x08804000) // relocated

	// Compute the guest address of .rodata: text=16 bytes, stub=8 bytes, mod=52 bytes -> 76 (0x4C)
	// Guest roBase = 0x0880404C -> lui r4, 0x0880; addiu r4, r4, 0x404C
	words := []uint32{
		0x3C040880, // lui a0, 0x0880
		0x2484404C, // addiu a0, a0, 0x404C
		0x03E00008, // jr ra
		0x8C820000, // lw v0, 0(a0)
	}
	boot := synthPRXWithRodata(words, ro, nil, []uint32{4})
	img, err := psp.BuildImage(boot)
	if err != nil {
		t.Fatal(err)
	}

	dirOff := filepath.Join(t.TempDir(), "off")
	if err := Generate(img, boot, nil, dirOff, nil); err != nil {
		t.Fatal(err)
	}
	cppOff, err := os.ReadFile(filepath.Join(dirOff, "lean_000.cpp"))
	if err != nil {
		t.Fatal(err)
	}
	if strings.Contains(string(cppOff), "0xCAFEBABEu") {
		t.Fatalf("default Generate should not fold .rodata:\n%s", cppOff)
	}

	dirOn := filepath.Join(t.TempDir(), "on")
	if err := GenerateWithOptions(img, boot, nil, dirOn, GenerateOptions{FoldRodata: true}, nil); err != nil {
		t.Fatal(err)
	}
	cppOn, err := os.ReadFile(filepath.Join(dirOn, "lean_000.cpp"))
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(cppOn), "0xCAFEBABEu") {
		t.Fatalf("GenerateWithOptions(FoldRodata:true) did not fold .rodata:\n%s", cppOn)
	}
}
