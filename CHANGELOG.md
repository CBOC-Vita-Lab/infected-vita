# What's New

## Version 2.2 — Two-Gun Controls Overhaul, SGX543 GPU & Platform Hardening (December 2026)

**Dedicated two-gun trigger controls (`R` = Primary Gun, `L` = Viral Gun with 10 Hz hold-to-fire) and refined twin-stick aiming, paired with a full cross-port engine, `vitaGL` (`0016`), PortableKit (`0104`), and Vita platform stability sweep — hardware-verified on retail PS Vita at `57.0 fps` avg (`57.8 fps` steady-state, `60 fps` peak) in Mission 1 on Zero-PC AOT (`+3.1 fps` over v2.1) with `221` packed `.gxp` shaders (`284 / 284` FP16 variants, `0` runtime compiles), `0` arena fallbacks, and `0` crashes.**

### Two-Gun Controls & Aim Feel Overhaul (`infected_controls`, `pad_layout`, `app_platform_hooks`, `CONTROLS.md`)
- **Dedicated Two-Gun Triggers on Handheld & Controller:**
  - **Handheld Modern default:** **`R` = Primary Gun** (weapon-aware solid full-auto / 10 Hz semi-auto) and **`L` = Viral Gun** (with new **10 Hz hold-to-fire pulsing** so holding `L` sprays viral shots effortlessly; direct face `Cross` and `Square` remain unmodified).
  - **`Swap triggers` now works on Handheld too:** Toggling **Swap triggers** in Settings swaps `L` and `R` (`L` = Primary Gun, `R` = Viral Gun) on handheld Vitas as well as swapping `L1/R1 <-> L2/R2` on DS3/DS4/PSTV.
  - **Rear Touch & DualShock:** Handheld Rear Touch Left (`y` tightened to `[80..520]`) = **Speed Boost** (`Circle`), Rear Touch Right = **Lock-On & Strafe** (`PSP R`). DS3/DS4/PSTV defaults to **`R2` = Primary**, **`L2` = Viral**, **`R1` = Lock-On**, **`L1`/`L3` = Boost**, **`R3`/SELECT tap = Map**.
- **Smoother Twin-Stick Aiming & Camera Feel:**
  - Tuned `aim_curve` to `0.55*|v| + 0.45*v^2` for finer micro-aim control at small stick deflections while keeping crisp full-speed turns.
  - Added Right Stick Y axial/cross deadzone (`|ry| < 0.22 || |ry| < 0.35*|rx|`) and gentle pitch auto-center (`18 deg/s` decay after `0.60 s` idle) so horizontal sweeps never drift the vertical pitch.
  - Kept yaw-lag tightening (`cam + 0xF8` / `cam + 0x108`) active while unlocked, updated `g_unlocked_gameplay` immediately inside `player_ctrl_wrapper()`, and eliminated the 1-frame Lock-On release tank-turn glitch.

### GPU, `vitaGL 0016` & PortableKit `0104` Upgrades
- **Freshly Harvested v2.2 Shaders (`221` Packed `.gxp` Binaries, `284 / 284` FP16 Variants, `0` Runtime Compiles):**
  - Added SGX543 FP16 `6.2e-5` `inversesqrt` NaN guards, `gl_FragColor` `[0, 1]` clamp, and `!defined(MIPPED_TEXTURE)` pre-fetch discard guards in `gl_shaders.cpp`, then re-harvested all `284 / 284` variants (+ `blit`, `sharpen`/`deband`, `fxaa-fast`, `overlay`) on retail PS Vita (`0` compile failures) and packed them into `shaders.vgxpack`.
- **Native 16-bit SGX543 Textures & GE Correctness (`PortableKit 0104`):**
  - Enabled native 16-bit SGX543 texture uploads (`5650`/`5551`/`4444`, promoting mipped `5551` to `RGBA8888` safely), fixed SGX543 `MASKFULL` (`7 -> 15`), added `GE CLEARMODE` handling, excluded 2D feedback draws from MSAA, and added audio sink startup/stall pre-roll guards.
  - Hardened On-Vita AOT (`arm_aot_mem`, `arm_aot`, `arm_aot_vfpu`, `arm_aot_hooks`, `fast_inflate`): native `USER_MAIN_RX` (`0x0C20D050`) + `kuKernelCpuUnrestrictedMemcpy`/`kuKernelFlushCaches`, 32-bit ARM `fast_inflate` dual-refill fix, overlapping `src_len==0` inflate fix, `pinned_dirty_` bitmask fix, and VFPU swapped-halfword peephole guard.
- **`vitaGL` Patch `0016` & Rebuilt `libvitaGL.a` (Zero `ku*` Imports):**
  - Replaced per-program uniform history with a global 512 KiB open-addressed `uni_hist` slab (`1024` entries, `2048` buckets, NEON hash), widened the uniform circular pool to 4 MiB (16 B-aligned with wraparound fence), added `sceGxmTransferFinish` mipmap sync + `1xN`/`Nx1`/`mipCount` `0->1` underflow guards, added `vgl_dcache_flush()` via `sceKernelSyncVMDomain` (zero `kubridge` imports), added `NO_DEBUG=1` OOM/signed-overflow guards, and fixed `glReadPixels`/`glBlitNamedFramebuffer`/16-bit subimage alignment and empty-GC wakeup skips.

### Vita Platform, Runtime, Power & Audio Stability
- **`kubridge_guard` & Runtime Safety:** Wrapped all `kuKernel*`/`kuPower*` calls in `kubridge_guard.cpp` (strictly inside `INFECTED_AOT_ONLY=ON`, keeping static PC builds 100% zero-`kubridge`), strongly linked `pthread_rwlock_*`, fixed null-FD `0x4` data abort in `__wrap__lseek_r`, enforced a `>= 128 KiB` stack floor in `__wrap_pthread_create`, and added `SCE_KERNEL_ATTR_THREAD_PRIO` + 3 s bounded timeout to the stdio lock.
- **Sleep/Resume, Clocks, Audio & Diagnostics:** Fixed 36–72 min sleep clock wraparound (2 s lag window + lock-free resume reseed), suppressed spurious boot-time `AFTER_SYSTEM_RESUME` events, kept a `444 MHz` clock floor under `500 MHz` profiles so post-sleep resume never stays stuck at `333 MHz`, narrowed PSVshellPlus detection to `PSVshellPlus_Kernel.skprx`, preserved `log.crash.txt` on unclean exit, recycled thread registry slots on join, fixed strict-aliasing in `audio_resample.h`, added a 150 ms post-resume audio drain-stall watchdog, hardened `app_movie_hwdec.cpp`, set explicit thread priorities (`ge-walker -12`, `io 8`, `hd 16`), and updated `gen_order_ld.py` hot-runtime pins (excluding `.text.unlikely.*`).

---

## Version 2.1.1 — Controls, Shooting & Camera Pitch Hotfix (December 2026)

**Fixes semi-auto shooting on `R` and `Cross`, fixes Right Stick vertical camera pitch & yaw-lag tightening, and hardens PS Vita handheld/virtual-pad port selection — hardware-verified in live Mission 1 gameplay on PS Vita with all `264` pre-compiled shaders (`0` runtime compiles).**

- **Semi-Auto & Full-Auto Weapon Shooting Fix (`infected_controls`, `pad_layout`, `app_platform_hooks`):**
  - Removed the `ctrl + 0x1E4` trigger-latch overwrite and replaced solid-`Cross` `native_auto_fire` with read-only active-weapon detection (`*(weapon + 0x68) == 0`).
  - Full-auto weapons (**MP5**, **Chainsaw**) hold solid `Cross` while holding **R** (`R2` on DS3/DS4) for uninterrupted continuous fire.
  - Semi-auto weapons (**Pistol**, **Shotgun**) pulse `Cross` cleanly at `10 Hz` (`50 ms` on / `50 ms` off — edge-safe at both 30 fps and 60 fps) when **Hold to fire** is enabled, firing at the weapon's full native fire rate while also letting quick single taps shoot immediately on release; direct **Cross** presses pass through unmodified.
- **Right Stick Camera Pitch & Yaw-Lag Tightening Fix (`infected_controls`):**
  - Fixed `kCamLookAtVtable` (`0x08ACDF20` -> `0x08ACDF4C`, the actual `CCameraLookAtPoint` vtable word at `cam + 4`), activating smooth **Right Stick Y** camera pitch (with native wall collision intact) and tight **Right Stick X** camera yaw follow (`cam + 0xF8` / `cam + 0x108`).
  - Preserved active Speed Boost acceleration (`player + 0x46C`) when strafing during boost.
- **Handheld / Virtual-Pad (`SCE_CTRL_TYPE_VIRT`) & Input Masking Hardening (`platform_vita`):**
  - Stopped polling `SCE_CTRL_TYPE_VIRT` on ports `1..4` ahead of handheld `port[0]` (`PHY`) and stopped forcing `ext_triggers = true` for virtual ports on handheld Vitas (only latching `ext_triggers` on real DS3/DS4, PSTV, or virtual pads reporting actual analog `lt`/`rt >= 64`).
  - Masked `ctrl_has_input()` to real gamepad buttons (`0x0000FFFF`, ignoring `SCE_CTRL_HEADPHONE` / `SCE_CTRL_INTERCEPTED` / volume / power bits) and ignored all-zero uninitialized stick samples; added one-shot `[pad]` port diagnostic logging.
- **Tests & Packaging:** Expanded `vita/selftest/t_pad_layout_host.cpp` (full-auto solid vs. semi-auto 10 Hz pulse edge safety at 30/60 fps, single-tap release, direct `Cross` passthrough, and hold-to-fire off); bumped `VITA_VERSION` to `02.11` with full real-Vita PGO, `order.ld`, and all `264` packed shaders (`shaders.vgxpack`).

---

## Version 2.1 — Hardware-Verified (December 2026)

**Controls reliability fixes, 44% faster warm boots, zero-fallback arena & crash elimination, full real-Vita GCC 15 PGO across the app/PortableKit/`vitaGL`, 264 harvested shaders (`0` runtime compiles), and verified Stock-Vita (`444 MHz`, no Core 3) & Heavy Horde `200%` stability (`9/9` hardware runs, `psp2core delta = 0`).**

### Real-Vita Hardware Highlights (`dist/2.1-ready/infected-aot-v2.1.vpk`)
- **Warm Boot Cut by 44% (`4.72 s -> 2.63 s`):** Direct `USER_RW` AOT reload (`1,001 ms -> 696 ms`), lazy `SceShaccCg` (`libshacccg.suprx` skipped completely on warm boots), pre-baked `boot_plate.bin`, and `264`-shader `VGXPACK1` (`142 ms` RAM load).
- **264 Harvested Shaders (`0` Runtime Compiles) & Direct FBO 0 `2× Hardware MSAA` Default:** Covers `284 / 284` FP16 variants in `variants.txt` (vertex-lit, pixel-lit `LIGHT_PIXEL`, bicubic `sharp`, edge-adaptive `edge`, `skin4`/`skin8`) plus `fxaa`, `sharpen`, `deband`, and `overlay` — verified with loose disk `shader_cache/v3/` cleared. Fresh installs now default `gfx.antialiasing` to **`msaa2`** (with one-time `aa_msaa2.done` migration from untouched `auto`) so players immediately get 1-scene Direct FBO 0 `2× Hardware MSAA` (`54–59 fps`) without an extra offscreen FBO resolve pass.
- **Full Real-Vita GCC 15 PGO + `order.ld` (`58` `.gcda` Units):** Profiled on real PS Vita hardware in Heavy Horde `200%/200%` across `infected`, `pk_runtime`, `gl_renderer`, platform (`28` units), and `libvitaGL.a` (`30` units), linked with `--section-ordering-file` hot-runtime pinning (`order.ld`).
- **Crash-Free Across All Scenarios (`9 / 9` Hardware Runs, `psp2core delta = 0`):**
  - **Mission 1 (`100%`, `500 MHz` + Core 3):** `53.9 fps` avg / `59.2 fps` peak (`66 MiB` free `USER_RW`, `0` arena fallbacks, `0` shader compiles).
  - **Heavy Horde (`200%/200%`, `500 MHz` + Core 3, 16 infected):** Full `87 s` mission completed at `50.2 fps` avg / `59.1 fps` peak (`0` VBO evictions across `1.0M+` hits, `0` arena fallbacks).
  - **Visual Stress (`pixel_lighting=on` + `sharpen=2` + `deband=2` + `2× MSAA` + `200%` Horde):** `44.4 fps` avg / `50.7 fps` peak with `0` shader compiles.
  - **Stock Vita Safety (`444 MHz`, `core3=0` without 4th core or OC):** `49.0 fps` in Heavy Horde `200%` and `54.3 fps` in Mission 1 (`100%`) with `0` crashes, plus verified update-install & `boot_guard` Safe-Mode recovery over existing `ux0:data/infected/`.
  - **Live Twin-Stick Controls (non-bot):** `4/4` hooks installed (`ctrl=lean cam=lean turn=lean cycle=lean cam_slots=3`) and live player tick confirmed.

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

### Graphics, Performance, Crash Fixes & Cross-Port Upgrades
- **Eliminated `vitaGL` / `rend_arena` `VGL_MEM_EXTERNAL` OOB Crash & Memory Leak (`7afb5bb`):**
  - Carved the `22 MiB` `infected_rend_arena` (`walker 10 MiB / gl 12 MiB`) inside newlib's heap (`__real_malloc`, `NEWLIB_HEAP_MIB=144`) so every arena pointer lies inside `vitaGL`'s `VGL_MEM_EXTERNAL` mapping, and wrapped `_realloc_r` + C++17 over-aligned `operator new/delete(..., std::align_val_t)`.
  - Hardened `vitaGL` `source/utils/mem_utils.c` so `vgl_free`/`vgl_realloc`/`vgl_malloc_usable_size` safely route `(unsigned)type >= VGL_MEM_EXTERNAL` to libc instead of indexing `mempool_mspace[255]` out of bounds, eliminating both the live shader-compile `data abort` and the `34,109` Core 1 arena fallbacks/leaks seen in v2.0.
  - Rebalanced `gl_ram_pool_mib` (`40 -> 32 MiB`) and `gl_circular_pool_mib` (`16 -> 8 MiB` with cached stream), raising steady-state `user_free` from `~9.2 MiB` to **`66 MiB`**.
- **Graphics Quality & `vitaGL 0014`–`0015` (`libvitaGL.a` Rebuilt with Real-Vita `VGL_PGO=USE`):**
  - Added `vitaGL` patches `0014`–`0015`: NEON `veorq_u32` `uni_hist_eq` (`60` `veor` insns in linked `_glDrawElements_CustomShadersIMPL`), hardware DMAC write-copy (`vglSetWriteCopyFallback(1); vglSetWriteCopy(3);`), FP32-VS / FP16-FS split shader compiler (`vglSetupRuntimeShaderCompilerFrag` + `#pragma warning(disable:7203)` retry + `SHARK_OPT_SAFE` fallback + per-shader `VGL_FP32` opt-out), tiled offscreen depth (`vglSetTiledOffscreenDepth`) + unsampled offscreen `SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED`, `vglAllocTextureMips`, cached `uniform.param_type`/`frag_param_type`, 3-word `uni_hist_tag` reject, `glScissor`/`glDepthMask`/`glClear` depth-write elision, `vgl_dummy_texunit` gap-fill for `SAMPLERS_SPEEDHACK`, inactive-FBO GC double-free guard, `glDeleteBuffers` unit clearing, `glTexSubImage2D` bounds validation, lazy `sceIoMkdir` dir cache, and `infected_rend_arena_bypass_push`/`pop` around lazy `start_shader_compiler()`.
  - Fixed dead `gfx.sharpen` under `direct_fbo0`, added `gfx.deband` (Jimenez 4-ALU interleaved gradient noise inside the sharpen pass) and `gfx.mip_blend` (optional `GL_LINEAR_MIPMAP_LINEAR` trilinear toggle), enabled cutout mipmaps (`GL_NEAREST_MIPMAP_NEAREST`), prevented premature `uv_verdict=2` lock, fixed `lift_hd_reason()` for live HD upscaling, added 63 new `shader_variants.txt` keys (including `LIGHT_PIXEL`, bicubic `sharp`, and edge-adaptive `edge` with `skip_inactive_pl` guard), and cut `LIGHT_PIXEL` shader cost 2.5–3× via FP16 early-discard + conditional `LIGHT_PIXEL_WORLD` (while preserving 100% hash identity across all 3,022 default non-`LIGHT_PIXEL` 3D shader outputs and default `direct_fbo0`).
  - Enabled `gl_cached_stream=true`, **8-way `StaticVboDirectory`** (`0` evictions across `1.0M+` Heavy Horde hits), stale `hd_release_queue_` `<= 85%` reset, `GL_HD_RELEASE_BATCH=8`, `GL_STATIC_UPLOAD_BUDGET=24`, 512-slot `sampler_front`, flat `cpu_pictures_[8]`, 2-way `program_front`, 8-entry `HotTexMemo`, and hoisted `mip_chain_scratch_`.
- **Core 0 AOT, Math & Static Recompiler Speedups:**
  - Inlined `Cmpdf2`/`Gtdf2`/`Floorf`/`RoundWS` (exact IEEE-754 ties-to-even via `vcvtr.s32.f32`)/`CeilWS`/`FloorWS`, added pure-integer `Divdi3`/`Udivdi3`/`Strcmp`/`Strlen` and Vita `aot_hook_memcpy`/`memset`/`strcpy` trampolines with `skip_vfp_save=true` (verified `0` VFP/NEON instructions), added inline pure-float Cephes `sinf`/`cosf` (`|x| < 8192`, `max_err = 5.96e-8`), and implemented `PK_HL_TRIG` (`vsin`/`vcos`/`vrot`) + remaining NEON VFPU ops (`vqmul.q`, `vcrs.t`, `vf2in`, `vscmp`, `vi2us`).
  - Synced static recompiler: widened `recomp/lean_vfpu_fast.h` NEON to `L==2`/`L==3` (`Load3`/`Store3`), mirrored Cephes `sinf`/`cosf` to `recomp/lean_abi.h`/`lean_vfpu.h`, ported `.rodata` constant folding (`rodata.go`) to Go `builder/leangen/`, added `vita/scripts/unpack_pgo_stream.py` + `HOT_RUNTIME_PINS` in `vita/scripts/gen_order_ld.py` + `INFECTED_PGO_BUILD_DIR` / `-fprofile-prefix-path` / `vita/app/build.sh --pgo-gen|--pgo-use|--order-file`, and fixed `tools/shader_variants/variants_in_cache.cpp` to default to Vita FP16 hashing.
- **Core 2/3 NEON Turbo & Bit-Exact Audio:**
  - Vectorized `texture_decode` (specialized DXT1/3/5 reciprocal LUTs with zero `/7`/`/5` divides, NEON `vtbl2_u8` 16-texel CLUT4, XXH3 `texture_key`), `mip_chain` (bit-exact NEON `halve()`/`scan_texels`/`alpha_coverage`), `hd_upscale`/`dxt_encode` (exact reciprocal LUTs + NEON), `ge_state` (NEON matrix/bone batching), `audio_resample.h` (2-frame Q-register Horner Catmull-Rom), and `sas_core` (bit-exact VAG voice batching + NEON mixing `run_const_nodecode`).
  - Added smooth 21 ms audio volume ramp, rate-switch resampler reset, and `AUDIO_RESTART_FADE` 64-frame ramp-in on stalled-producer restarts.
- **On-Vita Auto-LiveArea & Platform Hardening:**
  - **Automatic On-Vita LiveArea & Home-Screen Bubble Branding (`psp_livearea_autogen`):** Zero-PC AOT VPKs automatically extract `ICON0.PNG` / `PIC1.PNG` / `PIC0.PNG` from `Infected.iso` on first boot, compose palette-indexed Vita bubble/LiveArea PNGs + `template.xml`, and update `ur0:appmeta/<TITLE_ID>/` directly without slow Promoter IPC (preserving custom art and skipping in `< 1 ms` on warm boots).
  - **PortableKit Framework Sync (Patches `0099`–`0103`):** Brings in `fast_clock` (`sceKernelGetProcessTimeLow()` + lock-free 64-bit wraparound extension, ~376 ns), `fast_wait` (`PORTABLEKIT_FAST_WAITS_FRAME_CAP=1` + `cap_last` drift fix), `rtc::WallClock` sleep/pause wall-clock sync, OLED-safe in-app `gl_shot_at_s` PPM screenshots, AOT VFPU register cache, `sceGeBreak`/`Continue` sub-interrupts, interrupt deferral, `sceDmacMemcpy` NEON `memmove`, `sce_lbn` hex & `hle_threadman` double-map fixes, native loading bar (`overlay=cpu` fix), hardware movie scaffolding (`movie_hwdec=0`), MC3 CPU-movie sharp-resolve & in-bounds RT fixes, `64 MiB` offscreen RT budget, `walker-1207b` GE walker optimizations, ATRAC `AheadWorker` drain/join, scrolling Settings overlay, and unified `aim_curve` pitch control.
  - **ARMv7 RTABI, Allocator, Clocks & Resume Hardening:** Added pure-integer Thumb-2 `vita_aeabi_memops.S` covering all 12 `__wrap___aeabi_{memcpy,memmove,memset,memclr}{,4,8}` wrappers (with `<= 15 B` fast-path + `pld`, verified `0` VFP/NEON instructions), `<= 128 B` inline NEON fast-path in `vita_neon_memops.cpp`, 2-level uncached memblock bitmap (`g_infected_uncached_mb`), 1 s deferred boot ARM clock request (prevents racing PSVshellPlus `500 MHz` profiles), 20-try Core 3 boot probe (`25 ms` retry, `0x80000` mask readback, `spin_share` verification, Core 2 demotion on timeout), `log.1.txt` rotation + 8 MiB `log.txt` cap + 10 s async log flush, HUD-gated Core 0 `mallinfo()`, `fast_gettimeofday` resume rebase + seqlock atomics, `0157` suspend/resume with 300 ms settle, MiniVitaTV PHY-first P1 input, `vita_exit_trace.cpp` silent-exit wrappers, priority inheritance on `plat-log` mutexes, 2 s bounded joins, and Ad-Hoc reliability fixes.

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
