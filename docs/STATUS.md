# Status

What runs, where it was verified on real retail PS Vita hardware, and what remains open. Dates are 2026 unless a year is given. All console numbers come directly from the game's own `log.txt` (`[stat]`, `[play]`, `[vgl]`, `[mem-fast]`, and `[controls]` lines).

## Version 2.2

| What | State |
| --- | --- |
| Mission 1, combat, 500 MHz with the fourth core | 56.6 fps (61 s of automatic play, 29 December) |
| Mission 2, combat, same console | 57.0 fps over 55 s (the released code, 1 January 2027); 56.4 and 55.9 fps in two runs of 43 s before the last fix. The first 2.2 test build on the same scene: 38.7 fps |
| Mission 2, combat, without the fourth core (`core3=0`) | 49.0 fps over 51 s (the released code, 1 January 2027) |
| Longest run on the console | 357 s in mission 2: 52.6 fps on average over 305 s of combat, no crash, 8 screenshots right |
| Start time | about 3 s to the game; about 25 s for the first start after installing or updating |
| Check of the remembered drawing state (`gl_memo_verify=1`) | 2.08 million draws compared on the console, 0 differences |
| Controls, sleep and resume, screen dimming, PC-built package | not yet verified by hand on a console |

A 2.2 run of 21 December is not used as a result: it loaded compiled code left in the cache by an earlier build.
Technical changes: [CHANGES-2.2.md](CHANGES-2.2.md). Everything below was measured on **2.1 or earlier** and is labelled so.

## Version 2.1 in one paragraph


Version 2.1 runs natively on a retail PS Vita at full **`960×544` + `2× Hardware MSAA` + smooth `GL_LINEAR` + HD `2×` textures** across all **4 CPU cores** with **true Modern Twin-Stick controls**, **real-Vita GCC 15 PGO + `order.ld` across both the app/PortableKit runtime and `libvitaGL.a` (58 `.gcda` units)**, and **264 hardware-harvested precompiled shaders** (`shaders.vgxpack`, covering `284 / 284` FP16 variants plus FXAA, sharpen, deband, and overlay with **0 runtime shader compiles**):
- **Warm boot drops 44%** vs v2.0 (`4.72 s -> 2.63 s`; AOT cache reload `1,001 ms -> 696 ms`, lazy `SceShaccCg` skipped completely).
- **Zero-PC On-Vita Direct AOT (`INFECTED_AOT_ONLY=ON`, 4.3 MiB VPK, zero game code, `kubridge.skprx`)** averages **`53.9 fps`** (peaking **`59.2 fps`**) in Mission 1 (`100%/100%`), completes the full **Heavy Horde (`200%/200%`, 16 simultaneous infected)** mission in `87 s` at **`50.2 fps` avg / `59.1 fps` peak**, runs **Visual Stress (`pixel_lighting=on` + `sharpen=2` + `deband=2` + `2× MSAA` + `200%` Horde)** at **`44.4 fps` avg / `50.7 fps` peak** with `0` shader compiles, and runs safely on **Stock Vita (`444 MHz`, `core3=0` without 4th core or OC)** at **`49.0 fps`** in Heavy Horde `200%` and **`54.3 fps`** in Mission 1 (`100%`).
- **Memory & Arena Health:** `66 MiB` free `USER_RW` RAM during gameplay (`user_free = 67,584 KiB`, `phycont_free = 26,624 KiB`), **`0` `rend_arena` fallbacks** across `450,000+` allocations (down from `34,109` Core 1 fallbacks in v2.0), **`0` `static_vbo` evictions** across `1,008,030+` hits (8-way cache), **`0` `vitaGL` GC pauses**, and **`0` `alloc_fail`**.
- **PC-Built GCC 15 LTO + Real-Vita PGO (`INFECTED_AOT_ONLY=OFF`, zero `kubridge`)** remains available via `infected-build` (`58.8 fps` Mission 1 / `58.5 fps` Heavy Horde `200%` in v2.0 baseline, with all v2.1 runtime, GL, audio, memory, and control fixes included).

All **9 / 9** v2.1 real-hardware verification runs (including brand-new fresh-install default boot with `msaa=2` + `direct_fbo0=1`, update-install over existing `ux0:data/infected/` with Safe-Mode recovery, Stock `444 MHz` / no-Core-3, `500 MHz` + Core 3 Mission 1, Heavy Horde `200%`, Visual Stress, PGO capture, and non-bot live twin-stick controls) passed with **`psp2core delta = 0`** and **`clean exit`**.

---

## Version 2.1 on Real Hardware (PS Vita, December 2026)

Measured on retail PS Vita hardware with the final shipped `infected-aot-v2.1.vpk` (`4.3 MiB`, GCC 15 PGO across 58 TUs including `libvitaGL.a`, `order.ld`, 264-shader `shaders.vgxpack`, loose disk `shader_cache/v3/` cleared before testing to prove `0` shader compiles):

| Scenario | Clocks / Cores | Settings (`960×544`, HD `2×`) | Avg FPS | Peak FPS | Guest ms/f | Shaders Compiled | Arena Fallbacks | Free `USER_RW` | Crashes (`psp2core`) |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Warm Boot + Mission 1 (`100%`, 60 s)** | `498 MHz` + Core 3 | `2× HW MSAA`, `pixel_light=off` | **53.9** | **59.2** | 16.6 ms | **0** (`572` hits) | **0** (`108k` allocs) | **66 MiB** | **0** (`clean exit`) |
| **Heavy Horde (`200%/200%`, 87 s, Mission COMPLETED)** | `498 MHz` + Core 3 | `2× HW MSAA`, 16 infected max | **50.2** | **59.1** | 18.4 ms | **0** (`572` hits) | **0** (`129k` allocs) | **66 MiB** | **0** (`clean exit`) |
| **Visual Stress (`200%/200%`, 35 s)** | `498 MHz` + Core 3 | `2× MSAA` + `pixel_light=on` + `sharpen=2` + `deband=2` | **44.4** | **50.7** | 16.3 ms | **0** (`574` hits) | **0** (`74k` allocs) | **66 MiB** | **0** (`clean exit`) |
| **Stock Vita Heavy Horde (`200%/200%`, 40 s)** | **443 MHz, NO Core 3** | `2× HW MSAA`, `core3=0`, `arena(on)` | **49.0** | **56.8** | 18.9 ms | **0** (`572` hits) | **0** (`92k` allocs) | **66 MiB** | **0** (`clean exit`) |
| **Update-Install + Safe Mode Recovery (`100%`, 35 s)** | **443 MHz, NO Core 3** | Existing data + `boot_guard=2` Safe Mode | **54.3** | — | 16.7 ms | Harvested `91` | Safe Mode (`off`) | **81 MiB** | **0** (`clean exit`) |
| **Live Controls Verification (non-bot, 18 s)** | `498 MHz` + Core 3 | `layout=modern`, `auto_fire=on` | — | — | — | **0** (`572` hits) | **0** (`33k` allocs) | **66 MiB** | **0** (`4/4` hooks + tick) |

### Key v2.1 vs v2.0 Hardware Improvements

| Metric | v2.0 Hardware Baseline | v2.1 Hardware Verified | Delta |
| --- | ---: | ---: | --- |
| Warm boot to gameplay start (`boot: Starting the game`) | `4.72 s` | **`2.63 s`** | **`-44%` faster** |
| Cached AOT reload (`9,577` functions, `6,867 KiB`) | `1,001 ms` | **`696 ms`** | **`-30%` faster** |
| Packed shaders (`app0:shader_cache/shaders.vgxpack`) | `169` shaders (`217` variants) | **`264` shaders (`284/284` FP16 + post)** | **`0` runtime compiles** (incl. pixel-lit, sharpen, deband, FXAA) |
| Gameplay `USER_RW` free RAM | `~9–36 MiB` | **`66 MiB`** (`67,584 KiB`) | **No low-memory instability** |
| Core 1 `rend_arena` fallbacks | `34,109` (leaked `VGL_MEM_EXTERNAL`) | **`0`** across `450k+` allocs | **100% eliminated** |
| Static VBO evictions (Heavy Horde `200%`) | 4-way cache | **`0` evictions** across `1,008,030` hits (8-way) | **100% eliminated** |
| Pixel Lighting + Sharpen + Deband + `2× MSAA` + `200%` Horde | `10–14 fps` (v1.0) / uncached stalls | **`44.4 fps` avg (`50.7 fps` peak, `0` compiles)** | **Playable at 45–50 fps** |
| Stock Vita (`444 MHz`, `core3=0`, no OC / no 4th core) | Unverified | **`49.0 fps` Heavy Horde / `54.3 fps` M1 (`0` crashes)** | **Fully verified** |

---

## Version 2.0 on Real Hardware (PS Vita, 500 MHz via PSVshellPlus, December 2026)

All measurements at **`960×544` native, `2× Hardware MSAA`, `GL_LINEAR` smooth (`lod_bias = 0`), HD `2×` textures, 169 harvested shaders (`shaders.vgxpack`), `bench_hud = 0`**:

| Build | Scenario | Avg FPS | Peak FPS | Low 1% | Guest ms/f | Boot / Compile | Crashes (`psp2core`) |
| --- | --- | ---: | ---: | ---: | ---: | --- | ---: |
| **PC-Built GCC 15 LTO + Real-Vita PGO** (`INFECTED_AOT_ONLY=OFF`) | Mission 1 (`100%/100%`) | **58.8** | **60.0** | **51.6** | **11.4 ms** | Instant | **0** (`clean exit`) |
| **PC-Built GCC 15 LTO + Real-Vita PGO** (`INFECTED_AOT_ONLY=OFF`) | Heavy Horde (`200%/200%`) | **58.5** | **60.0** | — | — | Instant | **0** (`clean exit`) |
| **On-Vita Direct AOT Iter 4** (`INFECTED_AOT_ONLY=ON`, cold) | Mission 1 (`100%/100%`, 75 s) | **55.0** | **58.7** | 25.7 | **16.5 ms** | **10.80 s** (`7.03 MiB`) | **0** (`clean exit`) |
| **On-Vita Direct AOT Iter 4** (`INFECTED_AOT_ONLY=ON`, warm cache) | Heavy Horde (`200%/200%`, 16 infected) | **55.6** *(70 s active)* / **53.3** *(75 s total)* | **60.0 locked** | **50.9** *(at 60 fps peak)* | **15.7–17.1 ms** | **1.00 s** (`1,001 ms`) | **0** (`clean exit`) |

### On-Vita Direct AOT Optimization Progression (Mission 1, `100%/100%`, `960×544` + `2× HW MSAA` + HD `2×`)

| Iteration | Key Compiler Milestone | Avg FPS | Guest ms/f | Code Size | VFPU Fallbacks |
| --- | --- | ---: | ---: | ---: | ---: |
| Iter 0 | Initial direct MIPS → ARMv7 AOT | 24.8 | 39.7 ms | — | 114 |
| Iter 1 | 128-bit NEON VFPU lowering + initial hot-function profile | 49.6 | 19.2 ms | — | 7 |
| Iter 2.5 | Cross-block pinned `r4..r7` GPRs + `HostBase`s, `FuncSummary` IPA, pure-leaf inlining | 51.4 | 18.3 ms | 8.22 MiB | 7 |
| Iter 3 | Zero-stall NEON (`vld1`/`vst1` lane & dup, `vtrn`/`vswp`), `ConstPageBase`, native `vi2c`, resolved 849-fn profile | 53.6 | 17.6 ms | 8.17 MiB | 4 |
| **Iter 4 (Final)** | Dual-path zero-transpose `vmmul`, `r0..r3`-only VFPU scratch + `RegCache` `lv.q`/`sv.q`, fallthrough cache carry, out-of-line `indirect_slow_helper`, CFG-aware dead `fcr31` fusion | **55.0** | **16.5 ms** | **7.03 MiB** | **4** |

### Build, Offline & Hardware Release Gates (December 2026 — v2.1 Release)

* **`INFECTED_AOT_ONLY=ON` final production VPK (`infected-aot-v2.1.vpk`):** Builds `4.3 MiB` (`4,458,112 B`) VPK (SHA-256 `650c50aa0b1b0dda1d7e8812279e5e0560775e3a70a37b769ae19b65b058abd7`, `APP_VER 02.10`, `14` entries, `module/infected_core3.skprx`, `shader_cache/shaders.vgxpack` with `264` verified shaders covering `284/284` FP16 variants + post passes, `shader_cache/variants.txt`, `aot_profile.txt`, GCC 15 PGO across `58` real-Vita `.gcda` units including `libvitaGL.a`, `order.ld` hot-runtime pinning, and Direct FBO 0 `msaa2` fresh-install default). Passes `checkvpk_closure.py`, `pack_shaders.py --verify`, zero defined static `g_lean_entry`, zero weak undefined `pthread_*` functions, **0 VFP/NEON instructions** across all 12 `__wrap___aeabi_*` Thumb-2 wrappers and pure-int `aot_hook_{memcpy,memset,strcpy}`, and **60 NEON `veor` instructions** in linked `_glDrawElements_CustomShadersIMPL`.
* **`INFECTED_AOT_ONLY=OFF` default static-recomp build:** Builds cleanly, passes `checkvpk_closure.py`, and links with **zero `kubridge` symbols** and **zero weak undefined `pthread_*` functions**.
* **PortableKit & `vitaGL` patch replay:** `scripts/get-portablekit.sh` replays all **103 patches** cleanly on upstream `33800c4060c53f3233e08f8ab2cc4590a0872063` to exact tree `8089ed9ba8f592616104da31f3d9ec4a4ea59c84`; all **15 `vitaGL` patches** (`vitagl-0001`..`0015`) apply cleanly on `e119b3ec` and build `vita/sysroot/lib/libvitaGL.a` (rebuilt with `VGL_PGO=USE`).
* **PortableKit Host CTest (`PORTABLEKIT_ARM_AOT=ON`):** **63 / 63 runnable tests pass (100%)**, plus **5 / 5 ASan+UBSan** concurrency/cache/settings tests (`split_renderer`, `iso_cache`, `fast_loading`, `port_settings`, `settings_smoke`), **3,022 / 3,022** default 3D shader output hashes preserved identically, and bit-exact SAS voice batching.
* **Host & static checks:** `vita/scripts/test-host.sh`, `check_printf_args.py` (0 `%z` violations), `unpack_pgo_stream.py --selftest`, `pack_shaders.py --selftest`, `checkvpk_closure.py --selftest`, `bash -n`, and `py_compile` all pass.
* **Real-Vita hardware verification:** **9 / 9** real-console runs passed with **`psp2core delta = 0`**, `clean exit`, fresh-install `gfx.antialiasing = msaa2` + `direct_fbo0=1` verified, `0` shader compiles from `shaders.vgxpack`, `0` `rend_arena` fallbacks, `4/4` live twin-stick control hooks active, and OLED-safe in-app `960×544` screenshots visually verified across Mission 1, Heavy Horde `200%`, and Visual Stress (`pixel_lighting` + `sharpen` + `deband`).

---

## Historical Baseline: Version 1.0 on the Console (23 October 2026)

| What | Result |
| --- | --- |
| Mission 1, v1.0 defaults (`2×` pack, Split renderer, AA off, 30 fps cap) | 30 fps steady; game code 13–20 ms (core 0), GE walk/decode 13–27 ms (core 2) |
| v1.0 defaults + FXAA | 21 to 30 fps (improved to 30 fps for 164/181 s in v1.1) |
| v1.0 null-draw CPU ceiling (`gl_null_draw=1`) | 36 fps *(broken in v2.0 via GPU hardware skinning, 4-way static VBO cache, native hooks, and GCC 15 PGO)* |

---

## Key Vita Engineering Findings (Reusable Across Any VitaSDK / PortableKit Port)

* **Per-thread stack bounds:** The Vita kernel checks SP against TLS stack bounds; coroutine switching must widen those bounds on switch (PortableKit patch).
* **Static C++ pthread weak symbols:** Static libstdc++ links leave `pthread_cancel`/`pthread_once`/etc. as weak undefined symbols unless forced via `-u`, causing `std::mutex` and `thread_local` to silently fail (`vita/VITAGL_NOTES.md`, section 4).
* **Kernel syscall cost:** Event-flag signals (`~3.9 µs`) and clock reads (`~0.7 µs`) dominate hot loops; conditional signalling and 2-owner lock-free slab arenas eliminate Core 0/1/2 contention.
* **Cortex-A9 NEON cross-domain transfer stalls:** Replacing ARM↔NEON `vmov` with `vld1.32`/`vst1.32` lane/dup operations and in-register `vtrn.32`+`vswp` transposes removes ~20-cycle pipeline drains per VFPU op.
* **Out-of-line indirect slow paths & L1I packing:** Moving the 192-byte indirect-call fallback out of line shrinks generated AOT code by `1.37 MiB` and keeps hot virtual-dispatch functions inside Cortex-A9's 32 KiB L1I cache.

## Open Work

See [`KNOWN-ISSUES.md`](../KNOWN-ISSUES.md) for remaining visual polish items (intro movie tear lines, fire banding, and later-mission full playthroughs on hardware).
