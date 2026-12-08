# Status

What runs, where it was verified on real retail PS Vita hardware, and what remains open. Dates are 2026. All console numbers come directly from the game's own `log.txt` (`[stat]` and `[play]` lines) with zero estimation.

## In One Paragraph

Version 2.0 runs natively on a retail PS Vita at full **`960×544` + `2× Hardware MSAA` + smooth `GL_LINEAR` + HD `2×` textures** across all **4 CPU cores** with **true Modern Twin-Stick controls**:
- The **PC-built GCC 15 LTO + real-Vita PGO** build averages **`58.8 fps`** (`low1% = 51.6`, `guest = 11.4 ms`) in Mission 1 (`100%`) and **`58.5 fps`** in **Heavy Horde (`200%` enemy density & view distance)** with zero extra kernel plugins (`core3` bundled).
- The **Zero-PC On-Vita Direct AOT** build (`INFECTED_AOT_ONLY=ON`, 3.6 MiB VPK, zero game code, requires `kubridge.skprx`) compiles all `9,577` MIPS functions directly on the Vita in **`10.80 s`** (reloading from relocatable disk cache in **`1.00 s`** across ASLR slides) and averages **`55.0 fps`** (peaking **`58.7 fps`**, `guest = 16.5 ms`) in Mission 1 and **`55.6 fps` active / `60.0 fps` locked peak** in Heavy Horde `200%` (`16` simultaneous infected).

All runs exited cleanly (`clean exit`) with **`psp2core delta = 0`**.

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

### Build & Offline Verification Gates (December 2026 — v2.1 Work)

* **`INFECTED_AOT_ONLY=ON` production VPK (`dist/2.1-ready/infected-aot-v2.1.vpk`):** Builds `4.1 MiB` VPK (SHA-256 `55525f3e7c6dcde0b7b693723f49be3a0af6b19b5a244a711e547aa803a1f6dc`, `117 KiB` ELF segment gap, `module/infected_core3.skprx`, `shader_cache/variants.txt`, `aot_profile.txt`, on-Vita `psp_livearea_autogen`), passes `checkvpk_closure.py`, zero defined static `g_lean_entry`, zero weak undefined `pthread_*` functions, zero unresolved `__atomic_*_8`, and verified **0 VFP/NEON instructions** across all 12 `__wrap___aeabi_*` Thumb-2 wrappers.
* **`INFECTED_AOT_ONLY=OFF` default static-recomp build:** Builds cleanly (`120 KiB` ELF segment gap), passes `checkvpk_closure.py`, and links with **zero `kubridge` symbols** and **zero weak undefined `pthread_*` functions**.
* **PortableKit patch replay & `vitaGL` patch replay:** `scripts/get-portablekit.sh` replays all **101 patches** on upstream `33800c4060c53f3233e08f8ab2cc4590a0872063` to exact tree `20dc4d284be89e614b740d9114d080c660575bad`; all **14 `vitaGL` patches** (`vitagl-0001`..`0014`) apply cleanly on `e119b3ec` and build `vita/sysroot/lib/libvitaGL.a` with zero new warnings.
* **PortableKit Host CTest (`PORTABLEKIT_ARM_AOT=ON`):** **41 / 41 runnable tests pass (100%)**, plus **5 / 5 ASan+UBSan** concurrency/cache/settings tests (`split_renderer`, `iso_cache`, `fast_loading`, `port_settings`, `settings_smoke`), **3,022 / 3,022** default 3D shader output hashes preserved identically, and ASan+UBSan bit-exact SAS voice batching (`SAS_NO_BATCH=1` == batched).
* **Host & static checks:** `vita/scripts/test-host.sh`, `vita_neon_memops` ASan+UBSan stress test, `check_printf_args.py` (0 `%z` violations), `pack_shaders.py --selftest`, `checkvpk_closure.py --selftest`, `bash -n`, and `py_compile` all pass.
* **Pending real-Vita hardware test:** Real-console smoke/benchmark verification of v2.1 (controls, warm/cold boot & mission load timing, Mission 1 / Heavy Horde fps vs v2.0 baseline, and first-boot auto-LiveArea) will run once the console is free.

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
