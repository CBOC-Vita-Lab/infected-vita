# What's New

## Version 2.1 (Unreleased — Offline-Verified, Pending Real-Vita Hardware Soak)

**Controls reliability fixes, major boot & mission load-time reductions, cross-port performance/stability upgrades, and automatic on-Vita LiveArea & Home-screen bubble branding.**

### Controls & Input Fixes
- **Fail-Safe Twin-Stick Drive & Auto-Fire Gating (`infected_controls`, `app_platform_hooks`):** Only zeroes the PSP analog stick when `hook_drive_fresh()` is active, and only enables solid-`Cross` `native_auto_fire` (relying on `ctrl + 0x1E4` clearing) while `hook_tick_fresh()` confirms the player controller hook is actively ticking (including while locked on); if the hook is ever inactive, `pad_layout` automatically falls back to 15 Hz fire pulsing so holding `R` always shoots.
- **10-Step Aim Sensitivity Curve:** Fixed sensitivity indexing to match PortableKit's 10-step `controls.aim_sensitivity` (`1`–`10`, `95–405 deg/s`) instead of clamping `5`–`10` back down.
- **Resilient Hook Install & AOT `.rodata` Protection:** `controls::install()` no longer aborts if an optional helper is missing from the lean table (falls back to `pk_guest_call`), and AOT analysis excludes patched vtable slots (`mutable_rodata_addrs`) and `R_MIPS_32` sites from `.rodata` constant folding.
- **Handheld + Virtual-Pad (`SCE_CTRL_TYPE_VIRT`) / Paired DS3/DS4 (`ds4vita`) & `SCE_CTRL_INTERCEPTED` Fixes:** Stopped `SCE_CTRL_L1`/`SCE_CTRL_R1` on `SCE_CTRL_TYPE_VIRT` (virtual-pad plugins such as `reVita`/`MiniVitaTV`) from flipping `has_ext_triggers` on (which routed handheld `R` to Viral Gun `Square` instead of Primary Fire `Cross`); paired DS3/DS4 controllers on ports `1..4` are no longer starved by an idle handheld port `0`; removed `PAD_HOME` (`SCE_CTRL_PSBUTTON == SCE_CTRL_INTERCEPTED`) instant-quit so Quick Menu / plugins never exit the game; raised SELECT map-tap window to `500 ms`; eliminated ~20 MiB `direct_functions_` table expansion for sentinel hook addresses (`< 0x08800000`).

### Boot & In-Game Load-Time Optimizations
- **In-Game Mission Loading (`fast_loading` in `ClockMode::Realtime`, `set_fast_forward`, Native Inflate & Coalesced `IsoReadCache`):**
  - Enabled `fast_loading` in `ClockMode::Realtime` via monotonic `fast_load_offset_us_` (`kReadWindowUs = 1.5 s`, `kQuietUs = 80 ms`, zero-jitter `sleep_until_event`, immediate `update()`), bypassed `sceDisplaySetFrameBuf`'s `flip_limit_us()` throttle while silent disc loads are active, and added `GlRenderer::set_fast_forward(bool)` (200 ms thin-out skipping `show()`/`hold_frame_cap` while rotating scratch buffers) + `SplitRenderer` fast-forward early sync.
  - Added opt-in AOT `auto_inflate_hooks` (`raw_inflate`, guarded `zlib_uncompress`, and guarded single-shot `zlib_inflate` with 3-hop `u3` detection, unrolled `adler32`, and `Z_STREAM_END` repeat-call guard) to accelerate `.stream.zpm` level decompression with native ARMv7 `fastinflate`.
  - Upgraded `IsoReadCache` with foreground multi-block coalescing (`preload_run`, up to `512 KiB` per `sceIoPread`), learned `PKTR` predictive read-ahead trace (48-block replay), `4 MiB` bypass threshold, immediate 2-block speculative prefetch for `>= 16 KiB` sequential reads, ARMv7 acquire/release slot fencing, `-O3` compilation on ISO I/O units, and `64 KiB` host buffering for `ms0:` file I/O.
  - Added shared pre-opened `std::shared_ptr<IsoImage>` across `app_iso`, `boot_art`, `psp_livearea_autogen`, and `hle_io`, plus `intro_skip` (`Page::General` / `Key::GeneralIntroMovies`) to skip startup intro movies cleanly.
- **Warm-Boot Speedups:**
  - Enabled `vitaGL` lazy shader compiler (`vglSetLazyShaderCompiler(GL_TRUE)` + thread-safe `vgl_ensure_shader_compiler()` + `vglHasRuntimeShaderCompiler()`), eliminating `libshacccg.suprx` startup overhead when `shaders.vgxpack` satisfies all draws; added two-strike `shader_sentinel` (`__wrap_shark_compile_shader_extended`).
  - Enabled max clocks early in `plat::init()` (with PSVshellPlus `500 MHz` downclock guard), shrank `core3_probe_once` (`12 ms -> 3 ms`) and `clock_measure_mhz` (`13.5 ms -> 2.3 ms`), deferred settings logging until after `log_async_start()`, made `cost_probe` opt-in, consolidated migration markers, and skipped rewriting unchanged `variants.txt`.
  - Upgraded `PKAOT001` cache loading to direct `USER_RW` `load_cache_direct`, slicing-by-8 CRC32, in-place relocation, `stat`-based profile hashing, and lazy `aot_profile.txt` parsing on cache miss only.
  - Eliminated duplicate ISO9660 directory scans (with `scan_directory` scratch reuse) and warm-boot `BOOT.BIN` SHA-256 / `boot_art` PNG re-hashing via ISO `(size, mtime)` stamps, replaced `sha256_bytes()` with rolling 16-word 8×-unrolled `transform()` (~2× faster on Cortex-A9), fast-skipped unchanged `app_livearea_sync` assets with table-driven CRC32, and eliminated redundant vsynced `present()` calls in `app_ui` during loading screens.

### Graphics, Performance & Cross-Port Upgrades
- **Graphics Quality & `vitaGL 0014` (`libvitaGL.a` rebuilt):**
  - Added `vitaGL` patch `0014`: FP32-VS / FP16-FS split shader compiler (`vglSetupRuntimeShaderCompilerFrag` + `#pragma warning(disable:7203)` retry + `SHARK_OPT_SAFE` fallback + per-shader `VGL_FP32` opt-out), tiled offscreen depth (`vglSetTiledOffscreenDepth`) + unsampled offscreen `SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED`, `vglAllocTextureMips`, cached `uniform.param_type`/`frag_param_type` + fast `vec4` array `vgl_fast_memcpy`, 3-word `uni_hist_tag` reject, `glScissor`/`glDepthMask` elision, `sceIoMkdir` dir cache, and GC/refcount/NULL-guard fixes.
  - Fixed dead `gfx.sharpen` under `direct_fbo0`, added `gfx.deband` (Jimenez 4-ALU interleaved gradient noise inside the sharpen pass) and `gfx.mip_blend` (optional `GL_LINEAR_MIPMAP_LINEAR` trilinear toggle), enabled cutout mipmaps (`GL_NEAREST_MIPMAP_NEAREST`), prevented premature `uv_verdict=2` lock, fixed `lift_hd_reason()` for live HD upscaling, added 4 EASU variants to `shader_variants.txt`, and cut `LIGHT_PIXEL` shader cost 2.5–3× via FP16 early-discard + conditional `LIGHT_PIXEL_WORLD` (while preserving 100% hash identity across all 3,022 default non-`LIGHT_PIXEL` 3D shader outputs and default `direct_fbo0`).
  - Enabled `gl_cached_stream=true`, 512-slot `sampler_front`, flat `cpu_pictures_[8]`, 2-way `program_front`, 8-entry `HotTexMemo`, and hoisted `mip_chain_scratch_`.
- **Core 0 AOT & Static Recompiler Speedups:**
  - Inlined `Cmpdf2`/`Gtdf2`/`Floorf`/`RoundWS` (exact IEEE-754 ties-to-even via `vcvtr.s32.f32`)/`CeilWS`/`FloorWS`, added pure-int `Divdi3`/`Udivdi3`/`Strcmp`/`Strlen` trampolines (skipping 128 B `vpush`/`vpop d0..d7`), and implemented `PK_HL_TRIG` (`vsin`/`vcos`/`vrot`) + remaining NEON VFPU ops (`vqmul.q`, `vcrs.t`, `vf2in`, `vscmp`, `vi2us`).
  - Synced static recompiler: widened `recomp/lean_vfpu_fast.h` NEON to `L==2`/`L==3` (`Load3`/`Store3`), ported `.rodata` constant folding (`rodata.go`) to Go `builder/leangen/`, and upgraded `vita/scripts/gen_order_ld.py` (`--coverage 0.96`, `--min-funcs 64`, `--lr-weight 0.5`, `.text.unlikely.<sym>`, `CPP_EXCLUDE_RX` cold-symbol filter).
- **Core 2/3 NEON Turbo & Bit-Exact Audio:**
  - Vectorized `texture_decode` (specialized DXT1/3/5 reciprocal LUTs with zero `/7`/`/5` divides, NEON `vtbl2_u8` 16-texel CLUT4, XXH3 `texture_key`), `mip_chain` (bit-exact NEON `halve()`/`scan_texels`/`alpha_coverage`), `hd_upscale`/`dxt_encode` (exact reciprocal LUTs + NEON), `ge_state` (NEON matrix/bone batching), `audio_resample.h` (2-frame Q-register Horner Catmull-Rom), and `sas_core` (bit-exact VAG voice batching + NEON mixing `run_const_nodecode`).
- **On-Vita Auto-LiveArea & Platform Hardening:**
  - **Automatic On-Vita LiveArea & Home-Screen Bubble Branding (`psp_livearea_autogen`):** Zero-PC AOT VPKs automatically extract `ICON0.PNG` / `PIC1.PNG` / `PIC0.PNG` from `Infected.iso` on first boot, compose palette-indexed Vita bubble/LiveArea PNGs + `template.xml`, update `ur0:appmeta/<TITLE_ID>/`, and call `ScePromoterUtil` (preserving custom art and skipping in `< 1 ms` on warm boots).
  - **PortableKit Framework Sync (Patches `0099`–`0101`):** Brings in `fast_clock` (upgraded to `sceKernelGetProcessTimeLow()` + lock-free 64-bit wraparound extension, ~376 ns), `fast_wait` (`PORTABLEKIT_FAST_WAITS_FRAME_CAP=1` + `cap_last` drift fix), AOT VFPU register cache, `sceGeBreak`/`Continue` sub-interrupts, interrupt deferral, `sceDmacMemcpy` NEON `memmove`, `sce_lbn` hex & `hle_threadman` double-map fixes, native loading bar (`overlay=cpu` fix), hardware movie scaffolding (`movie_hwdec=0`), MC3 CPU-movie sharp-resolve & in-bounds RT fixes, `64 MiB` offscreen RT budget, `walker-1207b` GE walker optimizations, ATRAC `AheadWorker` drain/join, scrolling Settings overlay, and restored v2.0 graphics defaults (`gfx.sharpen=0`, `movie_filter=sharp`, `image_filter=smooth`).
  - **ARMv7 RTABI, Allocator & Clock Hardening:** Added pure-integer Thumb-2 `vita_aeabi_memops.S` covering all 12 `__wrap___aeabi_{memcpy,memmove,memset,memclr}{,4,8}` wrappers (verified 0 VFP/NEON instructions for ARM RTABI §5.3.4 compliance); hardened `vita_rend_arena` (single contiguous `sceKernelAllocMemBlock`, atomic `kMagic -> kFreed` CAS, per-class `remote_free`, `__wrap__free_r`, `__wrap_malloc_usable_size`, `OomHandler`); added strong `fast_gettimeofday_vita` via `sceKernelGetProcessTimeLow()`; added 64-iter `yield` spin fast-path in `plat::event_wait`, priority inheritance (`SCE_KERNEL_ATTR_THREAD_PRIO`) on `plat-log` mutexes, 2 s bounded joins in `platform_vita` and `SplitRenderer`, 32-bit atomics across `GeWorker`/`SplitRenderer`/`app_status`/`gl_vita`/`infected_controls`, `-fno-math-errno` + `-Wl,-O2`, Core 3 unreaped probe cleanup, OLED-safe `power_tick`, `[pace1]` hitch profiler, safe watchdog dump defaults, and Ad-Hoc reliability fixes.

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
