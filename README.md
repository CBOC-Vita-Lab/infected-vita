# Infected for PS Vita

**The 2005 PSP zombie shooter — rebuilt natively for PlayStation Vita at up to 60 FPS, full `960×544`, `2× Hardware MSAA`, HD `2×` textures, and true Twin-Stick shooter controls.**

No emulator. No downscaling. No compromised blurry filtering. *Infected*'s MIPS game code compiles directly to native ARMv7 + VFPv3-D32 + 128-bit NEON machine code, rendered on the Vita's SGX543 GPU across all **4 CPU cores** — with **two ways to install** from your own disc:

1. **PC-Built Native VPK (Maximum Speed — `58.8 fps` avg / `58.5 fps` Heavy Horde 200%, zero plugins required):** Built from your own `.iso` in minutes with **real-Vita GCC 15 PGO + LTO + `order.ld` + 264 precompiled shaders** (`shaders.vgxpack`).
2. **Zero-PC Vita-Only Direct AOT VPK (`53.9–55.0 fps` avg / `59.2–60.0 fps` peak, zero game code in VPK):** Install one **4.3 MiB** VPK + `kubridge.skprx`, copy your `Infected.iso` to `ux0:data/infected/`, and the PS Vita compiles the game directly on-device on first launch (reloading from disk cache in **`0.70 s`**, warm boot **`2.63 s`** on every launch after).

![Infected for PS Vita running on real hardware at 960x544 with 2x Hardware MSAA and HD 2x textures](docs/img/vita-60fps-msaa-combat.png)

**[Get the CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest)** · [Install guide](INSTALL.md) · [Settings menu](SETTINGS.md) · [Modern Twin-Stick Controls](CONTROLS.md) · [What's new](CHANGELOG.md) · [Hardware status](docs/STATUS.md)

> You need your own copy of *Infected* (US release, `ULUS-10054`, 1.02 `.iso`). Neither the PC builder nor the zero-PC AOT VPK contains any game code or assets.

---

## What's New in Version 2.1 — Controls, 44% Faster Warm Boot, Full Real-Vita PGO & 264 Precompiled Shaders

- **Shooting & Controls Fixed Across Handhelds, Virtual Pads & DS3/DS4:** Fixed handheld `R` shooting routing when virtual-pad plugins (`reVita`/`MiniVitaTV`) report `SCE_CTRL_TYPE_VIRT`, gated native auto-fire on live hook ticks with automatic 15 Hz fallback, fixed 10-step aim sensitivity (`95–405 deg/s`), fixed paired DS3/DS4 input priority, and removed accidental Quick-Menu (`SCE_CTRL_INTERCEPTED`) exits.
- **44% Faster Warm Boot (`4.72 s -> 2.63 s`) & Faster Level Loads:** Direct `USER_RW` AOT cache load (`696 ms`), lazy `SceShaccCg` (skipped when all shaders hit cache), pre-baked boot plate cache, coalesced `IsoReadCache` + `PKTR` read-ahead, Realtime `fast_loading`, and native ARMv7 `fastinflate` hooks.
- **264 Harvested Shaders (`0` Runtime Compiles) & Full Real-Vita GCC 15 PGO (`58` Units):** Packs `264` hardware-harvested shaders (`284 / 284` FP16 variants including `LIGHT_PIXEL`, bicubic `sharp`, edge-adaptive `edge`, plus `fxaa`, `sharpen`, `deband`, and `overlay`) into `shaders.vgxpack` alongside full real-Vita GCC 15 PGO across the app, PortableKit, and `libvitaGL.a` (`order.ld` hot-runtime pinning, NEON `uni_hist_eq`, DMAC write-copy, 8-way static VBO cache with `0` evictions).
- **66 MiB Free RAM, Zero Arena Fallbacks & Verified Stock-Vita (`444 MHz`, No Core 3) Safety:** Fixed the `VGL_MEM_EXTERNAL` out-of-bounds crash/leak (`0` `rend_arena` fallbacks across `450k+` allocs), defaulted fresh installs to single-scene Direct FBO 0 `2× Hardware MSAA` (`msaa2`), verified **44.4 fps avg (`50.7 fps` peak)** even with `pixel_lighting=on` + `sharpen=2` + `deband=2` + `2× MSAA` + `200%` Heavy Horde, verified **49.0–54.3 fps** on stock `444 MHz` without Core 3, and passed **9 / 9** real-Vita test scenarios (including fresh-install defaults, update-install & Safe-Mode recovery) with **`0` crashes (`psp2core delta = 0`)**. See [CHANGELOG.md](CHANGELOG.md) and [docs/STATUS.md](docs/STATUS.md) for full measured numbers.

---

## What's New in Version 2.0 — The 60 FPS, 2× MSAA & Zero-PC AOT Update

Version 1.x topped out at 30 fps (even with drawing disabled, v1.0's CPU pipeline hit a 36 fps ceiling). Version 2.0 re-engineers the entire CPU, GPU, and compiler stack from the ground up — **nearly doubling real-hardware frame rate while upgrading visual quality to native `960×544` + `2× Hardware MSAA`**:

- **Nearly 60 FPS at Full Native `960×544` + `2× Hardware MSAA`:**
  - **PC-Built (GCC 15 LTO + real-Vita PGO):** **`58.8 fps` avg** (`low1% = 51.6`, `guest = 11.4 ms`) in Mission 1 and **`58.5 fps` avg** in **Heavy Horde `200%`** (`2×` enemy density + `2×` view distance) with `2× HW MSAA`, smooth `GL_LINEAR` filtering (`lod_bias = 0`), and HD `2×` textures.
  - **Zero-PC On-Vita AOT (`INFECTED_AOT_ONLY=ON`):** **`55.0 fps` avg** (peaking **`58.7 fps`**, `guest = 16.5 ms`) in Mission 1 and **`55.6 fps` active / `60.0 fps` locked peak** in Heavy Horde `200%` — **93.5% of GCC 15 PGO performance with zero PC build step!**
- **Zero-PC Vita-Only Direct AOT Compiler (PortableKit Patch `0098`):**
  - Reusable direct MIPS Allegrex → ARMv7 + VFPv3-D32 + 128-bit NEON compiler running directly on PS Vita via `kubridge.skprx`.
  - First launch compiles all **9,577 functions** (`5,837` inlined call sites, `187` recovered jump tables, `44` native math/libc/softfp hooks, `924` zero-stall NEON VFPU ops) into `7.03 MiB` of native ARMv7 code in **`10.80 s`**, then saves a CRC32-verified relocatable disk cache (`ux0:data/infected/aot_cache_v1.bin`) that reloads in **`1.00 s`** on every subsequent boot.
  - Ships a pure numeric hot-function ordering profile (`app0:aot_profile.txt`, 849 `{guest_pc heat}` entries, zero game code) to pack hot loops into Cortex-A9 L1I/L2 cache.
- **Real-Vita PGO + Single-File Harvested Shaders (`VGXPACK1`) in `infected-build`:**
  - Cross-OS GCC 15 PGO (`.gcda`) + GNU `ld` `--section-ordering-file` (`order.ld`) work identically across Windows, macOS, and Linux (`--fast` skips LTO+PGO+`order.ld` for rapid test builds).
  - All **169 hardware-harvested shaders** pack into a single `shaders.vgxpack` file (`< 0.2 s` RAM warm-up) alongside `217` pre-linked variants (`variants.txt`) for zero mid-gameplay shader compile stalls.
- **GPU Hardware Skinning, 4-Way Static VBO Cache & Direct FBO 0 MSAA:**
  - Skinned character bone transforms execute directly in the SGX543 vertex shader instead of on the CPU (`vertex decode = 0.0 ms`).
  - A 4-way static GPU VBO cache eliminates redundant per-frame vertex uploads for static world/prop geometry.
  - Direct FBO 0 rendering with `2× Hardware MSAA` and automatic glow-pass elision eliminates full-screen resolve overhead while keeping edges clean and smooth.
- **True Modern Twin-Stick Controls (`CONTROLS.md`):**
  - Left stick moves, **Right stick delivers true 360° camera rotation**, `R` fires with optional **Auto-Fire**, `L` locks on & strafes, and **Rear Touch / PS TV `L2`/`R2`** cycle weapons — all toggleable live alongside Classic PSP layout in the in-game Settings menu.
- **4-Core Offload & Hardened Stability:**
  - Core 0 runs native game code, Core 2 walks GE display lists & decodes compact vertices, Core 1 submits GL draws via a zero-malloc 2-owner slab arena, and Core 3 runs audio, media decoding, async logging, and I/O read-ahead.
  - Boot-guard safe recovery, zero `%z` printf traps, clean sleep/wake recovery, and **`0` crashes (`psp2core delta = 0`)** across extended hardware soak tests.

---

## Real PS Vita Hardware Screenshots (`960×544`, `2× HW MSAA`, HD `2×`)

All four gameplay captures below were taken directly from the framebuffer of a **retail PS Vita** running at native **`960×544`** with **`2× Hardware MSAA`**, smooth `GL_LINEAR` filtering, and HD `2×` textures:

| | |
| --- | --- |
| ![Mission 1 shotgun combat on real PS Vita](docs/img/vita-60fps-msaa-combat.png) | ![Heavy Horde 200% combat on real PS Vita](docs/img/vita-60fps-msaa-horde.png) |
| **Mission 1 — 58.8 fps (PC PGO build)** · Native `960×544`, `2× HW MSAA`, HD `2×` | **Heavy Horde 200% — 58.5 fps** · `2×` enemies & view distance, `2× HW MSAA` |
| ![Zero-PC On-Vita AOT live combat on real PS Vita](docs/img/vita-aot-live-combat.png) | ![Burning street in Manhattan](docs/img/gameplay-fire.jpg) |
| **Zero-PC On-Vita AOT — 55.0 fps** · Compiled on-device in 10.8 s, pixel-identical | **Fire & frost in Manhattan** · Full `960×544` effects & HD `2×` textures |

---

## Real-Vita Hardware Performance Benchmarks

Measured directly on a retail PS Vita (`500 MHz` via PSVshellPlus profile, `960×544` native, **`2× Hardware MSAA`**, smooth `GL_LINEAR`, **HD `2×` textures**, 169 harvested shaders in `shaders.vgxpack`, `bench_hud=0`):

| Build | Install Method | Scenario | Avg FPS | Peak FPS | Guest ms/f | Boot / Compile | Plugins Needed |
| --- | --- | --- | ---: | ---: | ---: | --- | --- |
| **v2.0 PC-Built (GCC 15 LTO + Real-Vita PGO)** | `CBOC Vita Installer` / `infected-build` | **Mission 1 (`100%`)** | **58.8 fps** | **60.0 fps** | **11.4 ms** | Instant | None (`core3` bundled) |
| **v2.0 PC-Built (GCC 15 LTO + Real-Vita PGO)** | `CBOC Vita Installer` / `infected-build` | **Heavy Horde (`200%`)** | **58.5 fps** | **60.0 fps** | — | Instant | None (`core3` bundled) |
| **v2.0 Zero-PC On-Vita AOT (`INFECTED_AOT_ONLY`)** | Single 3.6 MiB VPK + ISO on Vita | **Mission 1 (`100%`)** | **55.0 fps** | **58.7 fps** | **16.5 ms** | **10.8 s** cold / **1.00 s** cached | `kubridge.skprx` |
| **v2.0 Zero-PC On-Vita AOT (`INFECTED_AOT_ONLY`)** | Single 3.6 MiB VPK + ISO on Vita | **Heavy Horde (`200%`, 16 infected)** | **55.6 fps*** | **60.0 fps locked** | **15.7 ms** | **1.00 s** cached (`1,001 ms`) | `kubridge.skprx` |
| *v1.1 Reference (prior release)* | PC-built | Mission 1 (`100%`, FXAA, 30 cap) | 30.0 fps | 30.0 fps | 13–20 ms | Instant | None |

<sub>*Active 70 s Heavy Horde gameplay average (`53.3 fps` across all 75 s including the final Mission Failed level-reload screen). Zero `psp2core` crashes (`delta = 0`) and `clean exit` across every benchmark run.</sub>

### By The Numbers

| | |
| --- | --- |
| **58.8 fps** | Mission 1 real-Vita average at full `960×544` + `2× HW MSAA` + HD `2×` textures (PC-built GCC 15 PGO+LTO) |
| **55.0 fps (60.0 peak)** | Zero-PC On-Vita AOT average compiled directly on the PS Vita (`2.41×` guest CPU speedup from initial AOT) |
| **10.8 s cold / 1.00 s warm** | On-Vita compile of all 9,577 MIPS functions into `7.03 MiB` ARMv7+NEON machine code, cached to disk across ASLR slides |
| **0.0 ms CPU skinning** | All character bone skinning runs natively on the Vita's SGX543 GPU vertex shader |
| **169 shaders / < 0.2 s** | Pre-harvested shaders packed into single-file `shaders.vgxpack` + 217 pre-linked variants |
| **4 CPU cores** | Core 0 game code, Core 2 GE walker/decode, Core 1 GL draw submission, Core 3 audio/media/I/O |
| **4× the pixels + 2× MSAA** | Native `960×544` with hardware multisampling vs the PSP's `480×272` |
| **9,577 functions · 44 native hooks** | Verified against the interpreter with 57,462 random trials and 10,562 recorded game states |

---

## Install — Choose Your Method

**You always need:**
- A PS Vita or PS TV with HENkaku / Ensō and VitaShell;
- Your own **Infected** disc image (US version, `ULUS-10054`, 1.02) as an `.iso` file (~562 MB; CSO and PBP are not supported).

### Option A — Maximum Performance (`58.8 fps`, No `kubridge` Required): PC Builder

1. **Dump your UMD** to `.iso` on a PSP with custom firmware such as [ARK-4](https://github.com/PSP-Archive/ARK-4) (`SELECT` → VSH Menu → `USB Device: UMD Disc` → USB Connection).
2. **Build & send to Vita** using either:
   - **[CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest)** (GUI for Windows, macOS, Linux — pick *Infected*, pick your `.iso`, press **Install**), **or**
   - **`infected-build`** standalone CLI / drag-and-drop:
     ```sh
     ./infected-build --vita <VITA_IP> Infected.iso
     # or over USB:
     ./infected-build --usb /Volumes/VITA Infected.iso
     ```
     Uses real-Vita GCC 15 PGO + LTO + `order.ld` + `shaders.vgxpack` automatically (add `--fast` for a ~3× faster non-LTO test build).
3. **Install & play:** Open `ux0:/infected.vpk` in VitaShell, press **CROSS**, and launch the **Infected** bubble!

### Option B — Zero-PC Vita-Only Install (`55.0 fps` / `60.0 fps` peak): On-Device AOT VPK

No PC compilation required — the VPK contains **zero game code** and compiles your disc directly on the PS Vita:

1. **Install [`kubridge.skprx`](https://github.com/TheOfficialFloW/kubridge/releases)** to `ur0:tai/kubridge.skprx`, add `ur0:tai/kubridge.skprx` under `*KERNEL` in `ur0:tai/config.txt`, and reboot your Vita.
2. **Install the AOT VPK** (`infected-aot.vpk`, 3.6 MiB) in VitaShell.
3. **Copy your `Infected.iso`** into `ux0:data/infected/Infected.iso`.
4. **Launch the Infected bubble.** First boot compiles all 9,577 functions in ~10.8 seconds and saves `ux0:data/infected/aot_cache_v1.bin`; every launch after loads in **1.00 second**.

See **[INSTALL.md](INSTALL.md)** for full step-by-step details, optional HD `2×` textures, `500 MHz` PSVshellPlus setup, and troubleshooting.

---

## Controls & In-Game Settings Menu

### Modern Twin-Stick Layout (Default)

| Input | Action |
| --- | --- |
| **Left Stick** | Move & strafe |
| **Right Stick** | Full 360° camera aim / turn |
| **R** | Fire (supports **Auto-Fire** toggle) |
| **L** | Lock on & strafe |
| **Square** | Viral gun |
| **Triangle / Cross / Circle** | Jump, melee, reload / contextual actions |
| **Rear Touch Left / Right** *(or **L2 / R2** on PS TV)* | Cycle primary / secondary weapons |
| **D-Pad** | Map & quick actions |
| **START** | Game pause menu |
| **Hold SELECT + START** *(or tap **top-right corner**)* | **Port Settings Menu** (live mid-game) |
| **Hold START + SELECT + L + R** | Clean exit to LiveArea |

See **[CONTROLS.md](CONTROLS.md)** for full Modern vs Classic (PSP) layout diagrams, sensitivity, deadzone, invert-Y, and PS TV DualShock 4 support.

### Live In-Game Settings Menu

| | | |
| --- | --- | --- |
| ![Graphics settings page](docs/img/settings-graphics.png) | ![Performance settings page](docs/img/settings-performance.png) | ![Controls settings page](docs/img/settings-controls.png) |

- **Graphics:** HD textures (`Auto` / `2×` / `4×` / `Off`), smooth `GL_LINEAR` filtering, mipmaps, anti-aliasing (**`MSAA 2×`** default, `Auto`, `FXAA`, `MSAA 4×`, `Off`), per-pixel lighting, effects resolution, movie scaling.
- **Performance:** Frame limit (**`60`** default / `30` / `Off`), frame skip, on-screen FPS HUD, resolution (`960×544` / `720×408`), split renderer threads, CPU clock (`444` / `500 MHz` with live measured clock), **Enemy Density (`100%–200%`)**, **View Distance (`100%–200%`)**.
- **Controls:** Modern Twin-Stick or Classic PSP layout, Auto-Fire, Right-Stick sensitivity & deadzone, Rear-Touch / L2+R2 weapon swap.

**[SETTINGS.md](SETTINGS.md)** documents every option and its measured Vita cost.

---

## For Developers & Future PSP Ports

The on-Vita ARMv7 + VFPv3-D32 + NEON AOT compiler, GPU hardware skinning, 4-way static VBO cache, and 4-core split renderer all live cleanly inside **[PortableKit](patches/portablekit/)** (98 reproducible patches applied by `scripts/get-portablekit.sh`) with **zero game-specific addresses**, ready to power future PSP-to-Vita ports!

| Document | Contents |
| --- | --- |
| [docs/BUILDING.md](docs/BUILDING.md) | `infected-build`, manual GCC 15 PGO+LTO build, and `--aot-only` zero-game-code VPK build |
| [builder/README.md](builder/README.md) | How `infected-build` kits pack cross-OS `.gcda` PGO + `order.ld` + `shaders.vgxpack` |
| [docs/STATUS.md](docs/STATUS.md) | Complete real-Vita hardware test ledger and measurements |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/GL_RENDERER.md](docs/GL_RENDERER.md) | Recompiler, on-Vita AOT compiler, split renderer, GPU skinning, static VBO cache |
| [vita/README-VITA.md](vita/README-VITA.md) | Every `config.txt` switch, diagnostics, ForVM sampler, benchmarks, and play-bot |
| [patches/portablekit/](patches/portablekit/) | All 98 PortableKit patches (including Patch `0098` reusable ARMv7+NEON AOT compiler) |

Quick manual Vita-only AOT build:
```sh
bash scripts/get-portablekit.sh
bash vita/app/build.sh --aot-only
```

---

## Credits & Legal

Developed with AI engineering assistance and verified end-to-end on retail PS Vita hardware. Built on [PortableKit](https://github.com/TeamGDB/PortableKit) (TeamGDB), [vitaGL](https://github.com/Rinnegatamante/vitaGL) (Rinnegatamante), [kubridge](https://github.com/TheOfficialFloW/kubridge) (TheOfficialFloW / Bythos14 — optional, Vita-only AOT build only), FFmpeg, VitaSDK, taiHEN, and the fourth-core unlock technique from [CapUnlocker](https://github.com/GrapheneCt/CapUnlocker) (GrapheneCt). See [CREDITS.md](CREDITS.md) for the complete list.

*Infected* was developed by Planet Moon Studios and published by Majesco Entertainment. This is an unofficial fan project, not affiliated with or endorsed by them or by Sony Interactive Entertainment. This repository contains **zero game code and zero game assets** — use it only with a copy of the game you own. Project code is MIT-licensed ([LICENSE](LICENSE)); built binaries link vitaGL (GPL-3.0) and FFmpeg (LGPL-2.1+) ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
