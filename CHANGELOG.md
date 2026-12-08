# What's New

## Version 2.1 (Unreleased — Offline-Verified, Pending Real-Vita Hardware Soak)

**Controls reliability fixes, major boot & mission load-time reductions, cross-port performance/stability upgrades, and automatic on-Vita LiveArea & Home-screen bubble branding.**

### Controls & Input Fixes
- **Fail-Safe Twin-Stick Drive (`infected_controls`, `app_platform_hooks`):** Only zeroes the PSP analog stick when the twin-stick hook has actively driven the player within the last 2 frames / 250 ms (using Vita monotonic `fast_clock` instead of `gettimeofday`), immediately clearing drive freshness on pause/cutscene/lock-on so movement can never lock up.
- **10-Step Aim Sensitivity Curve:** Fixed sensitivity indexing to match PortableKit's 10-step `controls.aim_sensitivity` (`1`–`10`, `95–405 deg/s`) instead of clamping `5`–`10` back down.
- **Resilient Hook Install & AOT `.rodata` Protection:** `controls::install()` no longer aborts if an optional helper is missing from the lean table (falls back to `pk_guest_call`), and AOT analysis excludes patched vtable slots (`mutable_rodata_addrs`) and `R_MIPS_32` sites from `.rodata` constant folding.
- **Handheld + Paired DS3/DS4 (`ds4vita`) & `SCE_CTRL_INTERCEPTED` Fixes:** Paired DS3/DS4 controllers on ports `1..4` are no longer starved by an idle handheld port `0`; removed `PAD_HOME` (`SCE_CTRL_PSBUTTON == SCE_CTRL_INTERCEPTED`) instant-quit so Quick Menu / plugins never exit the game; raised SELECT map-tap window to `500 ms`; eliminated ~20 MiB `direct_functions_` table expansion for sentinel hook addresses (`< 0x08800000`).

### Boot & In-Game Load-Time Optimizations
- **In-Game Mission Loading (`fast_loading` in `ClockMode::Realtime` + Native Inflate + `IsoReadCache`):**
  - Enabled `fast_loading` in `ClockMode::Realtime` via monotonic `fast_load_offset_us_` and bypassed `sceDisplaySetFrameBuf`'s `flip_limit_us()` throttle while silent disc loads are active.
  - Added opt-in AOT `auto_inflate_hooks` (`raw_inflate` + guarded `zlib_uncompress`) to accelerate `.stream.zpm` level decompression with native ARMv7 `fastinflate`.
  - Raised `IsoReadCache` bypass threshold to `4 MiB`, enabled immediate 2-block speculative prefetch for `>= 16 KiB` sequential reads, coalesced up to 4 contiguous blocks (`256 KiB`) per `sceIoPread`, and added `64 KiB` host buffering for `ms0:` file I/O.
- **Warm-Boot Speedups:**
  - Enabled max clocks early in `plat::init()` (with PSVshellPlus `500 MHz` downclock guard), deferred settings logging until after `log_async_start()`, made `cost_probe` opt-in, consolidated migration markers, and skipped rewriting unchanged `variants.txt`.
  - Upgraded `PKAOT001` cache loading to direct `sceIoRead`, slicing-by-8 CRC32, in-place relocation, and lazy `aot_profile.txt` parsing on cache miss only.
  - Eliminated duplicate ISO9660 directory scans and warm-boot `BOOT.BIN` SHA-256 / `boot_art` PNG re-hashing via ISO `(size, mtime)` stamps, made `sha256_bytes()` zero-copy, fast-skipped unchanged `app_livearea_sync` assets with table-driven CRC32, and eliminated redundant vsynced `present()` calls in `app_ui` during loading screens.

### On-Vita Auto-LiveArea & Cross-Port Performance / Stability Upgrades
- **Automatic On-Vita LiveArea & Home-Screen Bubble Branding (`psp_livearea_autogen`):** Zero-PC AOT VPKs now automatically extract `ICON0.PNG` / `PIC1.PNG` / `PIC0.PNG` from `Infected.iso` on first boot, compose palette-indexed Vita bubble/LiveArea PNGs + `template.xml`, update `ur0:appmeta/<TITLE_ID>/`, and call `ScePromoterUtil` (while preserving user custom art and skipping in `< 1 ms` on warm boots).
- **PortableKit Framework Sync (Patches `0099`–`0100`):** Brings in `fast_clock`, `fast_wait` (with `PORTABLEKIT_FAST_WAITS_FRAME_CAP=1` and `cap_last` drift fix), AOT VFPU register cache, `sceGeBreak`/`Continue` sub-interrupts, native loading bar (with `overlay=cpu` early-dismiss fix), hardware movie decode scaffolding (`movie_hwdec=0` default), MC3 CPU-movie sharp-resolve & in-bounds RT matching fixes, `64 MiB` offscreen RT budget eviction, `walker-1207b` GE walker optimizations (single-thread `placement_memo`, hoisted peek, inlined matrix store), ATRAC `AheadWorker` shutdown drain/join, scrolling Settings overlay (`MORE ^/v` for 10-row pages), and restored proven v2.0 graphics defaults (`gfx.sharpen=0`, `movie_filter=sharp`, `image_filter=smooth`).
- **ARMv7 Hot-Path & Platform Hardening:** Replaced per-draw/per-syscall 64-bit `ldrexd`/`strexd` atomics in `GeWorker`, `SplitRenderer`, and `app_status` with 32-bit atomics; removed guarded function-local statics in `frame_stats`; added uncached-VRAM guard and `:256` aligned NEON streaming stores in `vita_neon_memops`; added Core 3 unreaped probe thread cleanup, OLED-safe `power_tick`, `[pace1]` hitch profiler, safe opt-in watchdog dump defaults (`freeze_secs=10`, `freeze_dump=0`), and Galaxy/VitAdhoc Ad-Hoc reliability fixes.

---

## Version 2.0 — The 60 FPS, 2× Hardware MSAA, Twin-Stick & Zero-PC AOT Release

**Nearly double the frame rate at native `960×544` with `2× Hardware MSAA`, true Twin-Stick shooter controls, real-Vita PGO in `infected-build`, and a brand-new reusable Zero-PC On-Vita ARMv7+NEON AOT compiler.**

### 60 FPS Pipeline & Graphics Upgrades (Rounds 4–5)
- **Nearly 60 FPS on retail PS Vita hardware at full `960×544` + `2× Hardware MSAA` + smooth `GL_LINEAR` + HD `2×` textures:**
  - **Mission 1 (`100%`):** **`58.8 fps` avg** (`low1% = 51.6`, `guest = 11.4 ms`) — up from v1.x's 30 fps cap (36 fps CPU ceiling).
  - **Heavy Horde (`200%` enemy density & view distance):** **`58.5 fps` avg** with `2× HW MSAA` and HD `2×` textures active.
- **GPU Hardware Skinning:** Character skeletal skinning now executes directly in the SGX543 vertex shader instead of on the CPU (`vertex decode = 0.0 ms`).
- **4-Way Static VBO Cache:** Eliminates redundant per-frame vertex buffer uploads for static world and prop geometry.
- **Direct FBO 0 `2× Hardware MSAA` & Glow Elision:** Renders directly to FBO 0 with hardware multisampling (`2× HW MSAA` is now the default anti-aliasing mode) and skips zero-contribution glow passes.
- **169 Harvested Shaders in `VGXPACK1` (`shaders.vgxpack`):** Packs all 169 real-Vita harvested shaders into a single archive (`< 0.2 s` RAM warm-up) with 217 pre-linked variants (`variants.txt`) for zero mid-gameplay shader compile stalls.
- **Zero-Alloc 2-Owner Slab Arena, Core 3 Offload & Native Math/VFPU Hooks:** Offloads helper/audio/media/I/O work to Core 3, replaces per-draw heap allocations with a lock-free 2-owner Core 2/Core 1 slab arena, eliminates dynamic allocations in `GeListTable` and `WaiterList`, and adds 37+ native VFPv3-D32/softfp/libm hooks + fast VFPU lowerings.

### Zero-PC Vita-Only Direct AOT Compiler (PortableKit Patch `0098`, `INFECTED_AOT_ONLY=ON`)
- **Play without building on a PC:** Ships a **3.6 MiB zero-game-code VPK** (`vita/app/build.sh --aot-only`) that compiles `BOOT.BIN` directly on the PS Vita into ARMv7 + VFPv3-D32 + 128-bit NEON machine code via `ur0:tai/kubridge.skprx` (default static-recomp builds keep **zero `kubridge` dependency**).
- **Real-Vita AOT Performance:**
  - **Mission 1 (`100%`):** **`55.0 fps` avg** (peaking **`58.7 fps`**, `guest = 16.5 ms`) — **93.5% of GCC 15 PGO+LTO speed** (`2.41×` guest CPU speedup over initial AOT).
  - **Heavy Horde (`200%`, 16 simultaneous infected):** **`55.6 fps` active 70 s avg** (peaking **`60.0 fps` locked**, `low1% = 50.9`, `guest = 15.7 ms`; `53.3 fps` across all 75 s including final reload screen).
- **Fast Compile & Instant Cached Boots:** Cold-compiles all 9,577 functions (`5,837` inlined call sites, `187` jump tables, `44` native hooks, `924` zero-stall NEON VFPU ops, only `4` VFPU fallbacks) into `7.03 MiB` in **`10.80 s`**, then reloads from CRC32-verified relocatable `PKAOT001` disk cache in **`1.00 s`** (`1,001 ms`) across ASLR slides.
- **Compiler Architecture (Reusable across future PortableKit PSP ports):** Interprocedural `FuncSummary` fixed-point pass, loop-weighted cross-block pinned GPRs & `HostBase`s in `r4..r7`, `ConstPageBase` global-page caching, `RegCache`-integrated `lv.q`/`sv.q`/`lvs`/`svs`/`mtv`/`mfv`, zero-transpose dual-path NEON `vmmul`, pure-NEON column-linear `vtfm`/`vhtfm`, non-branch-target fallthrough cache carry (`flush_dirty_keep_clean`), shared out-of-line `indirect_slow_helper` (-1.37 MiB code size), multi-instruction gap + CFG-aware dead `fcr31` FPU compare-branch fusion, and bundled numeric hot-function profile (`app0:aot_profile.txt`, 849 entries, zero game code).

### Cross-OS Real-Vita PGO in `builder/` (`infected-build`)
- Synced all Round 5 recompiler optimizations into the Go `builder/leangen/` emitter.
- Wired real-Vita `.gcda` PGO profiles and `order.ld` section ordering into `builder/kit/` and `builder/cmd/infected-build/` using bare `-fprofile-use` (works identically across Windows, macOS, and Linux; `--fast` cleanly skips LTO, PGO, and `order.ld`).

### Modern Twin-Stick Controls & Polish
- **True 360° Right-Stick Camera** in Modern layout (`infected_controls.cpp`), configurable Auto-Fire, sensitivity, deadzone, invert-Y, and **Rear Touch / PS TV L2+R2** weapon cycling (`CONTROLS.md`).
- **Hardened Stability:** Boot-guard safe mode, `%z` printf static linter (`check_printf_args.py`), VPK closure gate (`checkvpk_closure.py`), LiveArea sync, Ad-Hoc stub/networking updates, and **`psp2core delta = 0`** across all verified hardware soak runs.

---

## Version 1.1 — November 2026

**The install update.** Your own disc in, a finished game on your Vita out, in about 10 minutes, and smoother pictures with nothing to set.

**Easier install**
- The CBOC Vita Installer (version 2.0) builds Infected on your own computer from your own disc on Windows 64-bit, macOS (Intel & Apple silicon), and Linux 64-bit, with instant disc validation and one-click VitaShell deployment.
- Standalone `infected-build` CLI / drag-and-drop produces a byte-identical `infected.vpk` across all three operating systems.

**Smoother play & stability**
- Auto anti-aliasing default and lighter 5–7 tap FXAA (`30 fps` for 164/181 s on Vita).
- Expanded alpha-test elision (71% of alpha-tested area) and 8× smaller compressed recolored HD textures (7.8 MB → 3.3 MB).
- Automatic PSVshellPlus `500 MHz` profile (`495 MHz` measured on Vita), background async logging, clean sleep/wake recovery, ISO read-ahead cache, title art boot screens, and full 18-row / 46-value settings menu test pass.

---

## Version 1.0 — October 23, 2026

**The first public version.** Native PS Vita port running Mission 1 at a steady 30 fps across all 4 CPU cores with full `960×544` rendering, optional `2×`/`4×` HD texture packs, Modern/Classic controls, and live in-game settings menu.

The full engineering record is in [docs/STATUS.md](docs/STATUS.md), [vita/LOG.md](vita/LOG.md), and [docs/history/](docs/history/).
