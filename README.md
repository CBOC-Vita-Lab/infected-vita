# Infected for PS Vita (v2.2)

**The 2005 PSP zombie shooter — transformed into a native PS Vita showcase running at full `960×544`, Direct `2× Hardware MSAA`, up to `60 FPS`, HD `2×` textures, live GPU cutscene upscaling, `2.63 s` warm boots, zero shader stutters, and true 360° Two-Gun Modern Twin-Stick shooter controls.**

No emulator. No downscaling. No blurry compromise. *Infected*'s MIPS game code compiles directly into native **ARMv7 + VFPv3-D32 + 128-bit NEON** machine code, running across all **4 CPU cores** on the Vita's SGX543 GPU with **real-Vita GCC 15 Profile-Guided Optimization (PGO)** across both the runtime and `libvitaGL.a` — with **two effortless ways to play** from your own disc:

1. **Zero-PC On-Vita AOT VPK (`4.3 MiB`, zero game code, zero PC build step):** Install one tiny VPK + `kubridge.skprx`, drop your `Infected.iso` in `ux0:data/infected/`, and the Vita handles **everything on-device** — AOT compilation, Home-screen bubble & LiveArea art extracted straight from your ISO, live `960×544` GPU cutscene upscaling, **`2.63 s` warm boots (`0.70–0.80 s` cached AOT reload)**, **`0` runtime shader compiles**, and **`57.0 avg / 60 peak fps`** out of the box with Direct `2× Hardware MSAA`!
2. **PC-Built Native VPK (Maximum Speed — `58.8 fps` avg / `58.5 fps` Heavy Horde `200%`, zero plugins required):** Built from your own `.iso` in minutes on Windows, macOS, or Linux via `CBOC Vita Installer` or `infected-build` with **GCC 15 LTO + real-Vita PGO + `order.ld` + 221 precompiled shaders (`284/284` FP16 variants)**.

![Infected for PS Vita running on real hardware at 960x544 with 2x Hardware MSAA and HD 2x textures](docs/img/vita-60fps-msaa-combat.png)

**[Get the CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest)** · [Install guide](INSTALL.md) · [Settings menu](SETTINGS.md) · [Modern Twin-Stick Controls](CONTROLS.md) · [What's new](CHANGELOG.md) · [Hardware status](docs/STATUS.md)

> You need your own copy of *Infected* (US release, `ULUS-10054`, 1.02 `.iso`). Neither the PC builder nor the zero-PC AOT VPK contains any game code or assets.

---

## Why Version 2.1 Is a Massive Leap Over v1 & v2.0

Version 1.x topped out at a `30 fps` cap (hitting a `36 fps` CPU ceiling even with drawing turned off, and dropping to `10–14 fps` with pixel lighting). Version 2.1 pushes the entire Vita engine — CPU, GPU, memory allocator, shader pipeline, I/O, and controls — to a whole new level, verified across **9 / 9 real-Vita hardware scenarios with `0` crashes (`psp2core delta = 0`)**:

| What Changed | v1.0 / v1.1 (Original Port) | **v2.1 (Hardware-Verified Now)** |
| --- | --- | --- |
| **Mission 1 (`960×544`, HD `2×`)** | `30 fps` cap (`36 fps` CPU ceiling) | **`58.8 fps`** (PC PGO+LTO) · **`53.9 avg / 59.2 peak`** (Zero-PC On-Vita AOT) |
| **Heavy Horde (`200%` enemies & view dist.)** | Below `30 fps` | **`58.5 fps`** (PC PGO+LTO) · **`50.2 avg / 59.1 peak`** (full mission completed on AOT) |
| **Stock Vita (`444 MHz`, NO 4th core / NO OC)** | Unverified | **`54.3 fps`** Mission 1 · **`49.0 fps`** Heavy Horde `200%` (`0` crashes) |
| **Pixel Lighting + Visual Extras** | `10–14 fps` + compile stalls | **`44.4 avg / 50.7 peak`** even with `pixel_lighting` + `sharpen=2` + `deband=2` + `2× MSAA` + `200%` Horde |
| **Default Anti-Aliasing** | Off (v1.0) / Auto FXAA (v1.1) | **Direct FBO 0 `2× Hardware MSAA`** out of the box (single-scene, zero resolve cost) |
| **Shader Stutters** | First-sight compile pauses | **`264` precompiled shaders (`shaders.vgxpack`) → `0` runtime compiles in every mode** |
| **Warm Boot Speed** | Standard boot (`4.72 s` in v2.0) | **`2.63 s` warm boot (`-44%` vs v2.0)** · **`0.70 s`** cached AOT reload |
| **Cutscene Upscaling** | Basic bilinear / early sharpen | **Live `960×544` GPU bicubic (`sharp`) & edge-adaptive (`edge`) upscaling**, precompiled (`0` stalls) |
| **Controls** | Classic PSP layout only | **True 360° Modern Twin-Stick**, rock-solid hold-to-fire across handheld, `reVita`/`MiniVitaTV` & DS3/DS4 |
| **RAM Headroom & Stability** | Fragmentation / arena fallbacks | **`66 MiB` free RAM**, **`0` arena fallbacks** (`450k+` allocs), **`0` VBO evictions** (`1M+` hits), **`0` crashes** |

### Headline Upgrades in Version 2.1
- **Full Real-Vita GCC 15 PGO + `order.ld` Across the Entire Stack (`58` Profiled Units):** Profiled directly on retail PS Vita hardware during Heavy Horde `200%` combat across the app, PortableKit runtime, GL renderer, Vita platform layer, **and `libvitaGL.a`** (NEON `veorq_u32` uniform-history compare, DMAC hardware write-copy, Cortex-A9 Thumb-2/NEON hot-runtime pinning).
- **`264` Harvested Shaders Packed in `VGXPACK1` (`0` Runtime Compiles):** Covers `284 / 284` FP16 shader variants (vertex-lit, `2.5–3×` faster FP16 per-pixel lighting, `skin4`/`skin8`, bicubic `sharp` & edge-adaptive `edge` movie/image scaling) plus `fxaa`, `sharpen`, `deband`, and `overlay` — letting `vitaGL`'s lazy shader compiler stay completely asleep on warm boots.
- **Direct FBO 0 `2× Hardware MSAA` Default (`~60 fps` Balance Out of the Box):** Brand-new installs (and untouched upgrades) default to `960×544`, **`60 fps` cap**, **Direct FBO 0 `2× HW MSAA`** (1 GXM scene, zero offscreen FBO resolve), **HD `2×` auto**, **Split 4-core renderer**, **`500 MHz`** (clean automatic fallback to `444 MHz` without PSVshellPlus), and **Modern Twin-Stick** controls.
- **`44%` Faster Warm Boots (`4.72 s → 2.63 s`) & Snappier Mission Loads:** Direct `USER_RW` AOT cache reload (`696 ms`), pre-baked `boot_plate.bin`, lazy `SceShaccCg`, Realtime `fast_loading`, coalesced multi-block `IsoReadCache` + `PKTR` predictive trace, native ARMv7 `fastinflate` hooks, and optional `general.intro_movies=skip`.
- **Two-Gun Controls & Twin-Stick Aim Overhaul (v2.2 Verified on Hardware):** Dedicated two-gun triggers on handheld (**`R` = Primary Gun** with weapon-aware solid full-auto / `10 Hz` semi-auto, **`L` = Viral Gun** with `10 Hz` hold-to-fire; **`Swap triggers`** now swaps `L`/`R` on handheld too; Rear Touch Left = Speed Boost, Rear Touch Right = Lock-On & Strafe; DS3/DS4/PSTV `R2` = Primary, `L2` = Viral, `R1` = Lock-On, `L1`/`L3` = Boost), refined `aim_curve`, RS Y axial deadzone + gentle pitch auto-center, yaw-lag tightening, and zero 1-frame Lock-On release glitch.
- **Zero-Crash Memory & Stock-Vita Hardening:** Fixed the `VGL_MEM_EXTERNAL` out-of-bounds crash/leak (eliminating v2.0's `34,109` Core 1 arena fallbacks down to **`0` across `450k+` allocations**), upgraded static VBO caching to **8-way (`0` evictions across `1.0M+` hits)**, raised steady-state `USER_RW` free RAM to **`66 MiB`**, added 1 s deferred boot clocks (zero PSVshellPlus races), automatic on-Vita LiveArea & bubble branding from your ISO, and verified **Stock Vita (`444 MHz`, `core3=0`)** + **update-install Safe Mode recovery** with **`0` crashes**.

---

## Real PS Vita Hardware Screenshots (`960×544`, `2× HW MSAA`, HD `2×`)

All gameplay captures below were taken directly from the framebuffer of a **retail PS Vita** running at native **`960×544`** with **`2× Hardware MSAA`**, smooth `GL_LINEAR` filtering, and HD `2×` textures:

| | |
| --- | --- |
| ![Mission 1 shotgun combat on real PS Vita](docs/img/vita-60fps-msaa-combat.png) | ![Heavy Horde 200% combat on real PS Vita](docs/img/vita-60fps-msaa-horde.png) |
| **Mission 1 — up to 59–60 fps** · Native `960×544`, `2× HW MSAA`, HD `2×` | **Heavy Horde 200% — 50–58.5 fps** · `2×` enemies & view distance, `2× HW MSAA` |
| ![Zero-PC On-Vita AOT live combat on real PS Vita](docs/img/vita-aot-live-combat.png) | ![Burning street in Manhattan](docs/img/gameplay-fire.jpg) |
| **Zero-PC On-Vita AOT — 53.9 avg / 59.2 peak** · Compiled on-device, pixel-identical | **Fire & frost in Manhattan** · Full `960×544` effects & HD `2×` textures |

---

## Real-Vita Hardware Performance Benchmarks

Measured directly on a retail PS Vita (`960×544` native, **`2× Hardware MSAA`**, smooth `GL_LINEAR`, **HD `2×` textures**, **`264` harvested shaders** in `shaders.vgxpack`, loose disk shaders cleared to verify **`0` runtime compiles**):

| Build | Scenario | Clocks / Cores | Avg FPS | Peak FPS | Shaders Compiled | Arena Fallbacks | Crashes (`psp2core`) |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| **v2.1 Zero-PC On-Vita AOT + PGO** | **Mission 1 (`100%`, 60 s)** | `500 MHz` + Core 3 | **53.9 fps** | **59.2 fps** | **0** (`572` hits) | **0** (`108k` allocs) | **0** (`clean exit`) |
| **v2.1 Zero-PC On-Vita AOT + PGO** | **Heavy Horde (`200%`, 87 s, Mission COMPLETED)** | `500 MHz` + Core 3 | **50.2 fps** | **59.1 fps** | **0** (`572` hits) | **0** (`129k` allocs) | **0** (`clean exit`) |
| **v2.1 Zero-PC On-Vita AOT + PGO** | **Visual Stress (`pixel_light` + `sharpen=2` + `deband=2` + `200%`)** | `500 MHz` + Core 3 | **44.4 fps** | **50.7 fps** | **0** (`574` hits) | **0** (`74k` allocs) | **0** (`clean exit`) |
| **v2.1 Zero-PC On-Vita AOT + PGO** | **Stock Vita Heavy Horde (`200%`, 40 s)** | **`444 MHz`, NO Core 3** | **49.0 fps** | **56.8 fps** | **0** (`572` hits) | **0** (`92k` allocs) | **0** (`clean exit`) |
| **v2.1 Zero-PC On-Vita AOT + PGO** | **Stock Vita Update-Install / Safe Mode (`100%`, 35 s)** | **`444 MHz`, NO Core 3** | **54.3 fps** | — | Harvested | Safe Mode | **0** (`clean exit`) |
| **v2.0 PC-Built (GCC 15 PGO+LTO)** | **Mission 1 (`100%`) / Heavy Horde (`200%`)** | `500 MHz` + Core 3 | **58.8 / 58.5 fps** | **60.0 fps** | **0** | — | **0** (`clean exit`) |
| *v1.1 Historical Baseline* | Mission 1 (`100%`, FXAA, 30 cap) | `500 MHz` + Core 3 | 30.0 fps | 30.0 fps | Runtime | — | 0 |

### By The Numbers

| | |
| --- | --- |
| **58.8 fps (PC) / 59.2 peak (On-Vita AOT)** | Real-Vita speed at full `960×544` + Direct `2× Hardware MSAA` + HD `2×` textures |
| **2.63 s warm boot (`-44%`)** | Direct `USER_RW` AOT cache reload (`696 ms`), lazy shader compiler, pre-baked boot plate |
| **264 shaders / 0 compiles** | Single-file `shaders.vgxpack` covering `284 / 284` FP16 variants + FXAA, sharpen, deband, overlay |
| **58 real-Vita PGO units** | GCC 15 PGO across the app, PortableKit runtime, GL renderer, platform, **and `libvitaGL.a`** + `order.ld` |
| **44.4 fps (50.7 peak) maxed out** | `pixel_lighting=on` + `sharpen=2` + `deband=2` + `2× MSAA` + `200%` Heavy Horde (**3–4× v1.0**) |
| **49.0–54.3 fps Stock Vita** | Verified crash-free at retail `444 MHz` with `core3=0` (no overclock and no 4th core needed) |
| **66 MiB free RAM · 0 fallbacks** | Lock-free `rend_arena` inside newlib heap (`0` fallbacks across `450k+` allocs; `0` VBO evictions across `1M+` hits) |
| **4 CPU cores · 0.0 ms CPU skinning** | Core 0 native game code, Core 2 GE walker/decode, Core 1 GL submission, Core 3 audio/media/I/O; SGX543 GPU skinning |

---

## Install — Choose Your Method

**You always need:**
- A PS Vita or PS TV with HENkaku / Ensō and VitaShell;
- Your own **Infected** disc image (US version, `ULUS-10054`, 1.02) as an `.iso` file (~562 MB; CSO and PBP are not supported).

### Option A — Zero-PC Vita-Only Install (Recommended for Instant Setup): On-Device AOT VPK

Everything happens **directly on your PS Vita** — zero PC compilation, zero game code in the VPK:

1. **Install [`kubridge.skprx`](https://github.com/TheOfficialFloW/kubridge/releases)** to `ur0:tai/kubridge.skprx`, add `ur0:tai/kubridge.skprx` under `*KERNEL` in `ur0:tai/config.txt`, and reboot your Vita.
2. **Install the v2.2 AOT VPK** (`infected-aot-v2.2.vpk`, `4.2 MiB`, with all `221` precompiled shaders covering `284 / 284` FP16 variants built in) in VitaShell.
3. **Copy your `Infected.iso`** into `ux0:data/infected/Infected.iso`.
4. **Launch the Infected bubble.** First boot compiles all `9,577` MIPS functions directly on the Vita, saves `ux0:data/infected/aot_cache_v1.bin`, and automatically sets up Home-screen & LiveArea art from your ISO. Every launch after warm-boots in **`2.63 seconds`** (`0.70 s` AOT reload) with **`0` shader compiles** and **Direct `2× Hardware MSAA`** enabled out of the box!

### Option B — Maximum Performance (`58.8 fps`, Zero `kubridge` Required): PC Builder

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

See **[INSTALL.md](INSTALL.md)** for full step-by-step details, optional HD `2×` textures, `500 MHz` PSVshellPlus setup, and troubleshooting.

---

## Controls & In-Game Settings Menu

### Modern Twin-Stick Layout (Default)

| Input | Action |
| --- | --- |
| **Left Stick** | Move & strafe |
| **Right Stick** | Full 360° camera aim / turn (`1–10` sensitivity, `95–405 deg/s`) |
| **R** *(or **R2** on PS TV/DS3/DS4)* | Fire (supports **Auto-Fire** hold-to-shoot, default ON) |
| **L** *(or **L2**)* | Lock on & strafe |
| **Square** | Viral gun |
| **Triangle / Cross / Circle** | Jump, melee, reload / contextual actions |
| **Rear Touch Left / Right** *(or **L2 / R2** on PS TV)* | Cycle primary / secondary weapons |
| **D-Pad / SELECT** | Map & quick actions |
| **START** | Game pause menu |
| **Hold SELECT + START** *(or tap **top-right corner**)* | **Port Settings Menu** (live mid-game) |
| **Hold START + SELECT + L + R** | Clean exit to LiveArea |

See **[CONTROLS.md](CONTROLS.md)** for full Modern vs Classic (PSP) layout diagrams, sensitivity, deadzone, invert-Y, and PS TV DualShock 4 support.

### Live In-Game Settings Menu

| | | |
| --- | --- | --- |
| ![Graphics settings page](docs/img/settings-graphics.png) | ![Performance settings page](docs/img/settings-performance.png) | ![Controls settings page](docs/img/settings-controls.png) |

- **Graphics:** HD textures (**`Auto`** / `2×` / `4×` / `Off`), smooth `GL_LINEAR` filtering, mipmaps, mip blending (trilinear), anti-aliasing (**`MSAA 2×`** default, `Auto`, `FXAA`, `MSAA 4×`, `Off`), **Sharpen (`0–10`)**, **Deband (`0–10`)**, fast FP16 **Pixel Lighting**, effects resolution, live GPU **Movie Scaling (`Sharp` / `Edge` / `Bilinear`)** & **Image Scaling (`Smooth` / `Sharp` / `Edge`)**.
- **Performance:** Frame limit (**`60`** default / `30` / `Off`), frame skip (**`Auto`**), on-screen FPS HUD, resolution (**`960×544`** / `720×408`), split renderer threads (**`Split`**), CPU clock (`444` / **`500 MHz`** with live measured clock), **Enemy Density (`100%–200%`)**, **View Distance (`100%–200%`)**.
- **Controls & General:** Modern Twin-Stick or Classic PSP layout, Auto-Fire, 10-step Right-Stick sensitivity, deadzone, Rear-Touch / L2+R2 weapon swap, and **Intro Movies (`Play` / `Skip`)**.

**[SETTINGS.md](SETTINGS.md)** documents every option and its measured Vita cost.

---

## For Developers & Future PSP Ports

The on-Vita ARMv7 + VFPv3-D32 + NEON AOT compiler, GPU hardware skinning, 8-way static VBO cache, fast FP16 shaders, Realtime `fast_loading`, native `fastinflate`, and 4-core split renderer all live cleanly inside **[PortableKit](patches/portablekit/)** (`104` reproducible patches applied by `scripts/get-portablekit.sh`) alongside `18` `vitaGL` patches (`vita/scripts/patches/vitagl-0001..0018`) with **zero game-specific addresses**, ready to power future PSP-to-Vita ports!

| Document | Contents |
| --- | --- |
| [docs/BUILDING.md](docs/BUILDING.md) | `infected-build`, manual GCC 15 PGO+LTO build, and `--aot-only` zero-game-code VPK build |
| [builder/README.md](builder/README.md) | How `infected-build` kits pack cross-OS `.gcda` PGO + `order.ld` + `shaders.vgxpack` |
| [docs/STATUS.md](docs/STATUS.md) | Complete real-Vita hardware test ledger and v2.1 measurements |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/GL_RENDERER.md](docs/GL_RENDERER.md) | Recompiler, on-Vita AOT compiler, split renderer, GPU skinning, 8-way static VBO cache |
| [vita/README-VITA.md](vita/README-VITA.md) | Every `config.txt` switch, diagnostics, ForVM sampler, benchmarks, and play-bot |
| [patches/portablekit/](patches/portablekit/) | All `104` PortableKit patches (including reusable ARMv7+NEON AOT compiler, fast loads & Wave 4) |

Quick manual Vita-only AOT build:
```sh
bash scripts/get-portablekit.sh
bash vita/app/build.sh --aot-only --pgo-use <gcda_dir> --order-file <order.ld> --shader-cache <shader_dir>
```

---

## Credits & License

Built on [PortableKit](https://github.com/CBOC-Vita-Lab/PortableKit), [vitaGL](https://github.com/Rinnegatamante/vitaGL), [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK), [VitaSDK](https://vitasdk.org/), [FFmpeg](https://ffmpeg.org/), and [kubridge](https://github.com/TheOfficialFloW/kubridge) (optional, only for the zero-PC AOT VPK).

*Infected* © Planet Moon Studios / Majesco Entertainment. This project is an independent native reimplementation / compatibility layer containing **no copyrighted game code, binaries, or assets**.
