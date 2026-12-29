# Infected for PS Vita (version 2.2)

*Infected*, the 2005 PSP zombie shooter, running natively on the PS Vita: full screen at 960x544, smoother edges, and twin-stick
controls. It is not an emulator. You bring your own disc image.

| | |
| --- | --- |
| ![Mission 1 combat on a PS Vita](docs/img/vita-60fps-msaa-combat.png) | ![Fire in a Manhattan street](docs/img/gameplay-fire.jpg) |

**[Install guide](INSTALL.md)** · [Controls](CONTROLS.md) · [Settings](SETTINGS.md) · [What's new](CHANGELOG.md) · [Known issues](KNOWN-ISSUES.md)

The game aims for 60 frames a second. Measured on test builds of version 2.2 at 500 MHz, in combat: about
57 in mission 1 and about 55 in mission 2, which is busier. It starts in about 3 seconds; the very first start prepares the game and
takes about 25 seconds.

## What you need

- A PS Vita or PS TV with HENkaku or Enso, and VitaShell.
- In **Settings > HENkaku Settings**, **Enable Unsafe Homebrew** turned on.
- Your own *Infected* disc image: US version, `ULUS-10054`, 1.02, as an `.iso` file. CSO and PBP do not work.

Nothing here contains the game's code, art or sound.

## Two ways to install

**On the Vita only (no PC build).** The game is prepared on the console the first time you start it.

1. Install [`kubridge.skprx`](https://github.com/TheOfficialFloW/kubridge/releases) v0.3.1 or newer (required): copy it to `ur0:tai/`,
   add `ur0:tai/kubridge.skprx` under `*KERNEL` in `ur0:tai/config.txt`, and reboot.
2. Install `infected-aot-v2.2.vpk` in VitaShell.
3. Copy your disc image to `ux0:data/infected/Infected.iso`.
4. Start **Infected**. The first start takes longer; later starts use the saved result.

**Built on your PC (no kernel plugin).** Use the [CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest)
or the `infected-build` tool on Windows, macOS or Linux. This version also needs `ur0:data/libshacccg.suprx` on the Vita
(install it with [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D)).

The [install guide](INSTALL.md) has both, step by step.

## Controls (Modern layout, the default)

| Vita | DualShock / PS TV | Action |
| --- | --- | --- |
| Left stick | Left stick | Move and strafe |
| Right stick | Right stick | Aim the camera |
| **R** | **R2** | Primary gun (hold to fire) |
| **L** | **L2** | Viral gun (hold to fire) |
| Rear touch, upper right | **R1** | Lock on and strafe |
| Rear touch, upper left | **L1** or **L3** | Speed boost |
| Tap **SELECT** | Tap **SELECT** or **R3** | Map |
| **START** | **START** | Pause |

The face buttons still do what they did on the PSP. A **Classic** layout keeps the PSP's buttons. See [CONTROLS.md](CONTROLS.md).

## Settings

Hold **SELECT + START** for half a second, or tap the top-right corner of the screen. The menu covers HD textures, anti-aliasing,
frame limit, enemy density, view distance, controls and more. [SETTINGS.md](SETTINGS.md) explains every row. To leave the game,
hold **START + SELECT + L + R** for about a second.

## New in 2.2

- **R** fires the primary gun and **L** the viral gun. Lock-on moved to the rear touch pad.
- The camera keeps a look up or down while you stand still.
- The screen stays on in missions and movies.
- Fixes for sleep and resume, for picture glitches and for possible crashes.

Updating from 2.1.1? **The buttons have changed**: read [What's new](CHANGELOG.md).

## Credits

This port is made by CBOC-Vita, with AI assistance in the code and documents. It builds on
[PortableKit](https://github.com/TeamGDB/PortableKit) (the recompiler and PSP system layer),
[vitaGL](https://github.com/Rinnegatamante/vitaGL) and vitaShaRK, [VitaSDK](https://vitasdk.org/), [FFmpeg](https://ffmpeg.org/),
[kubridge](https://github.com/TheOfficialFloW/kubridge) and others. The full list and licences: [CREDITS.md](CREDITS.md) and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

*Infected* was developed by Planet Moon Studios and published by Majesco Entertainment. This project is not affiliated with them.

## For developers

[Building](docs/BUILDING.md) · [Measurements and test status](docs/STATUS.md) · [Technical changes in 2.2](docs/CHANGES-2.2.md) ·
[Architecture](docs/ARCHITECTURE.md) · [Renderer](docs/GL_RENDERER.md) · [`config.txt` switches and diagnostics](vita/README-VITA.md) ·
[The builder](builder/README.md)
