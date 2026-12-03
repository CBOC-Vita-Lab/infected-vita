package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

const samplePGOKit = `{
 "format": 1, "name": "Infected-Vita-builder", "os": "linux", "arch": "amd64",
 "game": {"titleId": "INFC00001", "name": "Infected", "version": "01.00", "bootSha256": "abc"},
 "tools": {"cxx": "toolchain/bin/arm-vita-eabi-g++", "ar": "toolchain/bin/arm-vita-eabi-gcc-ar", "nm": "toolchain/bin/arm-vita-eabi-nm",
           "readelf": "toolchain/bin/arm-vita-eabi-readelf", "elfCreate": "toolchain/bin/vita-elf-create", "fself": "toolchain/bin/vita-make-fself"},
 "profile": "game/profile.json",
 "compile": {"tool": "cxx", "args": ["-O3", "-flto", "-frandom-seed={stem}", "-ffile-prefix-map={kit}=/kit", "-c", "gen/{stem}.cpp", "-o", "obj/{stem}.o"], "cwd": "work",
             "sources": ["lean_[0-9]*.cpp", "lean_table.cpp"]},
 "archive": {"tool": "ar", "args": ["rcs", "{lib}", "{objs}"], "order": ["lean_[0-9]*.o", "lean_table.o"], "deleteFirst": true},
 "link": {"tool": "cxx", "argsFile": "game/link/link.args", "jobs": 2, "extraArgs": ["-ffile-prefix-map={work}=/work", "-g0"], "orderLd": "game/link/order.ld"},
 "pgo": {"dir": "game/pgo", "args": ["-fprofile-use", "-fno-profile-values", "-fprofile-partial-training", "-fprofile-correction", "-Wno-missing-profile"]},
 "postLinkCheck": {"tool": "nm", "args": ["{out}"], "failIfLineMatches": "^ +w (pthread_|sched_)", "message": "weak"},
 "textPad": {"object": "game/link/obj/infected/src/text_pad.cpp.o", "hint": 0, "minFreeBytes": 8192,
             "check": {"tool": "readelf", "args": ["-lW", "{elf}"]}, "fix": {"source": "x", "tool": "cxx", "args": ["-DINFECTED_TEXT_PAD={pad}", "-o", "{padObject}"]}},
 "elfCreate": {"tool": "elfCreate", "args": ["{elf}", "{velf}"]},
 "fself": {"tool": "fself", "args": ["-c", "{velf}", "{eboot}"]},
 "vpk": {"zip": "infected.vpk", "entries": ["sce_sys/param.sfo", "eboot.bin"], "eboot": "eboot.bin"},
 "minDiskBytes": 700000000,
 "files": {}
}`

func hasArg(args []string, want string) bool {
	for _, a := range args {
		if a == want {
			return true
		}
	}
	return false
}

func hasArgPrefix(args []string, prefix string) bool {
	for _, a := range args {
		if strings.HasPrefix(a, prefix) {
			return true
		}
	}
	return false
}

func TestPGOKitParsingAndBackwardsCompat(t *testing.T) {
	k, err := ParseKit("/kit", []byte(samplePGOKit))
	if err != nil {
		t.Fatal(err)
	}
	dir, args := k.pgoConfig()
	if dir != "game/pgo" {
		t.Fatalf("pgoConfig dir = %q, want game/pgo", dir)
	}
	if len(args) != 5 || args[0] != "-fprofile-use" {
		t.Fatalf("pgoConfig args = %v", args)
	}
	if k.Link.OrderLd != "game/link/order.ld" {
		t.Fatalf("OrderLd = %q", k.Link.OrderLd)
	}

	// Fallback when pgoDir/pgoArgs are placed inside compile block.
	compilePGO := strings.Replace(sampleKit, `"sources": ["lean_[0-9]*.cpp", "lean_table.cpp"]`,
		`"sources": ["lean_[0-9]*.cpp", "lean_table.cpp"], "pgoDir": "game/pgo", "pgoArgs": ["-fprofile-use", "-Wno-missing-profile"]`, 1)
	kc, err := ParseKit("/kit", []byte(compilePGO))
	if err != nil {
		t.Fatal(err)
	}
	if d, a := kc.pgoConfig(); d != "game/pgo" || len(a) != 2 || a[0] != "-fprofile-use" {
		t.Fatalf("compile fallback pgoConfig = (%q, %v)", d, a)
	}

	// Format 1 kit without PGO remains 100% backwards-compatible.
	plain, err := ParseKit("/kit", []byte(sampleKit))
	if err != nil {
		t.Fatal(err)
	}
	if d, a := plain.pgoConfig(); d != "" || a != nil {
		t.Fatalf("plain kit should have no PGO: (%q, %v)", d, a)
	}
	if plain.Link.OrderLd != "" {
		t.Fatalf("plain kit OrderLd = %q", plain.Link.OrderLd)
	}
}

func TestStagePGOAndCleanup(t *testing.T) {
	kitDir := t.TempDir()
	workDir := t.TempDir()
	pgoSrc := filepath.Join(kitDir, "game", "pgo")
	if err := os.MkdirAll(pgoSrc, 0o755); err != nil {
		t.Fatal(err)
	}
	gcda0 := []byte("adcg\x00\x00\x00\x00payload0")
	gcdaT := []byte("adcg\x00\x00\x00\x00payloadT")
	if err := os.WriteFile(filepath.Join(pgoSrc, "lean_000.gcda"), gcda0, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(pgoSrc, "lean_table.gcda"), gcdaT, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(pgoSrc, "ignore.txt"), []byte("nope"), 0o644); err != nil {
		t.Fatal(err)
	}

	k, err := ParseKit(kitDir, []byte(samplePGOKit))
	if err != nil {
		t.Fatal(err)
	}
	b := &Builder{kit: k, work: workDir, created: []string{"obj"}}
	if err := b.stagePGO(); err != nil {
		t.Fatal(err)
	}

	got0, err := os.ReadFile(filepath.Join(workDir, "obj", "lean_000.gcda"))
	if err != nil || string(got0) != string(gcda0) {
		t.Fatalf("staged lean_000.gcda: %q %v", got0, err)
	}
	gotT, err := os.ReadFile(filepath.Join(workDir, "obj", "lean_table.gcda"))
	if err != nil || string(gotT) != string(gcdaT) {
		t.Fatalf("staged lean_table.gcda: %q %v", gotT, err)
	}
	if _, err := os.Stat(filepath.Join(workDir, "obj", "ignore.txt")); err == nil {
		t.Fatal("non-gcda file should not be staged")
	}

	created := b.createdNames()
	if !hasArg(created, filepath.Join("obj", "lean_000.gcda")) || !hasArg(created, filepath.Join("obj", "lean_table.gcda")) {
		t.Fatalf("createdNames missing staged gcda files: %v", created)
	}

	b.cleanup(true)
	for _, n := range []string{"lean_000.gcda", "lean_table.gcda"} {
		if _, err := os.Stat(filepath.Join(workDir, "obj", n)); err == nil {
			t.Fatalf("%s survived cleanup", n)
		}
	}
}

func TestStagePGOMissingDirErrors(t *testing.T) {
	kitDir := t.TempDir()
	k, err := ParseKit(kitDir, []byte(samplePGOKit))
	if err != nil {
		t.Fatal(err)
	}
	b := &Builder{kit: k, work: t.TempDir()}
	if err := b.stagePGO(); err == nil || !strings.Contains(err.Error(), "game/pgo") {
		t.Fatalf("expected missing game/pgo error, got %v", err)
	}
	if err := os.MkdirAll(filepath.Join(kitDir, "game", "pgo"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := b.stagePGO(); err == nil || !strings.Contains(err.Error(), "no .gcda") {
		t.Fatalf("expected empty game/pgo error, got %v", err)
	}
}

func TestPGOAndOrderLdArgsNormalVsFast(t *testing.T) {
	kitDir := t.TempDir()
	workDir := t.TempDir()
	if err := os.MkdirAll(filepath.Join(kitDir, "game", "link"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(kitDir, "game", "link", "link.args"),
		[]byte("-o\n{out}\n{lean}\ngame/link/obj/infected/src/text_pad.cpp.o\n-flto={jobs}\n-flto-partition=balanced\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	orderFile := filepath.Join(kitDir, "game", "link", "order.ld")
	if err := os.WriteFile(orderFile, []byte("*(.text.hot)\n"), 0o644); err != nil {
		t.Fatal(err)
	}

	k, err := ParseKit(kitDir, []byte(samplePGOKit))
	if err != nil {
		t.Fatal(err)
	}
	b := &Builder{kit: k, work: workDir, jobs: 2}

	cargs, err := b.compileArgsFor("lean_000")
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"-flto", "-fprofile-use", "-fno-profile-values", "-fprofile-partial-training", "-fprofile-correction", "-Wno-missing-profile"} {
		if !hasArg(cargs, want) {
			t.Errorf("compileArgsFor missing %q: %v", want, cargs)
		}
	}
	if hasArgPrefix(cargs, "-fprofile-use=") || hasArgPrefix(cargs, "-fprofile-dir=") {
		t.Errorf("compileArgsFor must use bare -fprofile-use without =DIR: %v", cargs)
	}

	elf := filepath.Join(workDir, "infected.elf")
	largs, err := b.linkArgsFor("", elf)
	if err != nil {
		t.Fatal(err)
	}
	wantOrder := "-Wl,--section-ordering-file," + filepath.ToSlash(orderFile)
	for _, want := range []string{"-flto=2", "-fprofile-use", "-Wno-missing-profile", wantOrder} {
		if !hasArg(largs, want) {
			t.Errorf("linkArgsFor missing %q: %v", want, largs)
		}
	}

	// Custom text pad substitution still works alongside PGO and order.ld.
	padArgs, err := b.linkArgsFor("/tmp/custom_pad.o", elf)
	if err != nil {
		t.Fatal(err)
	}
	if !hasArg(padArgs, "/tmp/custom_pad.o") || !hasArg(padArgs, wantOrder) {
		t.Fatalf("pad substitution broke linkArgsFor: %v", padArgs)
	}

	// --fast strips LTO, PGO flags, and order.ld cleanly.
	b.Opt.Fast = true
	fastCArgs, err := b.compileArgsFor("lean_000")
	if err != nil {
		t.Fatal(err)
	}
	if hasArg(fastCArgs, "-flto") || hasArg(fastCArgs, "-fprofile-use") || hasArg(fastCArgs, "-Wno-missing-profile") {
		t.Errorf("fast compileArgsFor kept LTO/PGO flags: %v", fastCArgs)
	}
	fastLArgs, err := b.linkArgsFor("", elf)
	if err != nil {
		t.Fatal(err)
	}
	if hasArgPrefix(fastLArgs, "-flto") || hasArg(fastLArgs, "-fprofile-use") || hasArgPrefix(fastLArgs, "-Wl,--section-ordering-file") {
		t.Errorf("fast linkArgsFor kept LTO/PGO/order.ld flags: %v", fastLArgs)
	}

	// Backwards-compatible kit without PGO / order.ld emits neither.
	plainKit := strings.Replace(sampleKit, `"files": {"game/profile.json": {"sha256": "SHA", "size": 5}}`, `"files": {}`, 1)
	pk, err := ParseKit(kitDir, []byte(plainKit))
	if err != nil {
		t.Fatal(err)
	}
	bp := &Builder{kit: pk, work: workDir, jobs: 2}
	pc, err := bp.compileArgsFor("lean_000")
	if err != nil {
		t.Fatal(err)
	}
	if hasArg(pc, "-fprofile-use") {
		t.Errorf("plain kit should not add PGO compile flags: %v", pc)
	}
	pl, err := bp.linkArgsFor("", elf)
	if err != nil {
		t.Fatal(err)
	}
	if hasArg(pl, "-fprofile-use") || hasArgPrefix(pl, "-Wl,--section-ordering-file") {
		t.Errorf("plain kit should not add PGO/order.ld link flags: %v", pl)
	}
}
