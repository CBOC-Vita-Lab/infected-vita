# Install Infected on a PS Vita

You need a PS Vita (or PS TV) with HENkaku / Ensō and VitaShell, and your own copy of the PSP game **Infected** (US version, `ULUS-10054`, 1.02) as an `.iso` file.

Version 2.2 can be installed in two ways. Both run the game natively on the Vita and use the same settings and controls.

| Method | PC needed? | Needs on the Vita |
| --- | --- | --- |
| **Option 1: built on your PC** (CBOC Vita Installer or `infected-build`) | Yes, once | Nothing more |
| **Option 2: on the Vita only** (`infected-aot-v2.2.vpk`) | No | `kubridge.skprx` |

> Neither option distributes any game code or assets. You always supply your own `Infected.iso`.

A hacked Vita is the one prerequisite: [HENkaku](https://henkaku.xyz/) or Ensō, and [VitaShell](https://github.com/TheOfficialFloW/VitaShell/releases). See [vita.hacks.guide](https://vita.hacks.guide/) for every firmware.

**Before installing anything:** on the Vita, open **Settings > HENkaku Settings** and turn on **Enable Unsafe Homebrew**.

---

## Step 1 — Dump your disc as an ISO

A Vita has no UMD drive, so copy your disc with a PSP 1000, 2000, or 3000 running custom firmware such as [ARK-4](https://github.com/PSP-Archive/ARK-4):

1. Insert the *Infected* UMD in the PSP and connect it via USB.
2. On the PSP home screen, press **SELECT** to open the VSH menu and set **USB Device** to **UMD Disc**.
3. Open **Settings → USB Connection**.
4. Copy the `.iso` file from the drive that appears.

Only the US release works: **`ULUS-10054`, version 1.02**. CSO and PBP files are not supported.

---

## Option 1A — Easiest PC install: CBOC Vita Installer

Requires Windows 64-bit, macOS (10.13+ Intel or 11+ Apple silicon), or Linux 64-bit, and ~1 GB free disk space while building.

1. Download and open the **[CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest)** (version 2.0 or newer).
2. On your Vita, open **VitaShell** and press **SELECT** (FTP or USB).
3. Pick **Infected** and select your `.iso`. The installer validates your disc immediately.
4. Click **Install**, then **Allow**. The installer downloads the builder kit once, builds the game on your computer, and sends `infected.vpk` + `Infected.iso` to your Vita.
5. Install `ux0:/infected.vpk` in VitaShell if prompted, then open the **Infected** bubble on your LiveArea home screen!

---

## Option 1B — Standalone `infected-build` (Wi-Fi or USB)

Download `Infected-Vita-builder-<your-os>.tar.gz` from the release page, unpack it, and:

(On a Mac, if macOS blocks the file: **System Settings > Privacy & Security > Open Anyway**.)

* **Interactive (double-click):** double-click `infected-build` (or `Install-Infected-macOS.command` / `Install-Infected-Windows.bat`), drag your `Infected.iso` into the window, and enter your VitaShell FTP IP or drag your Vita USB drive.
* **One-command Wi-Fi install (VitaShell FTP):**
  ```sh
  ./infected-build --vita 192.168.1.50 Infected.iso
  ```
* **One-command USB install (VitaShell USB):**
  ```sh
  ./infected-build --usb /Volumes/VITA Infected.iso
  ```
* **Fast test build (`--fast`) / VPK-only update (`--skip-iso`):** add `--fast` to skip link-time optimisation (a much quicker build, a somewhat slower game), or `--skip-iso` if `Infected.iso` is already in `ux0:data/infected/`.

Then on your Vita: open `ux0:/infected.vpk` in VitaShell, press **CROSS**, and launch the **Infected** bubble.

---

## Option 2 — On the Vita only

`infected-aot-v2.2.vpk` contains no game code. The Vita prepares the game from your disc image the first time you start it.

1. **Install `kubridge.skprx`, v0.3.1 or newer (required):**
   - Download [`kubridge.skprx`](https://github.com/TheOfficialFloW/kubridge/releases) and place it at `ur0:tai/kubridge.skprx`.
   - Add `ur0:tai/kubridge.skprx` under `*KERNEL` in `ur0:tai/config.txt`.
   - Reboot your Vita.
2. **Install the VPK:** copy `infected-aot-v2.2.vpk` to `ux0:` and install it in VitaShell.
3. **Copy your disc image** to `ux0:data/infected/Infected.iso`.
4. **Start Infected.** The first start takes longer while the game is prepared; let it finish. The result is saved in
   `ux0:data/infected/aot_cache_v1.bin` and used by later starts.

> Developers can build this VPK from source with `bash vita/app/build.sh --aot-only` (see [`docs/BUILDING.md`](docs/BUILDING.md)).

---

## Before the first start

* **Shader compiler (`libshacccg.suprx`), optional.** Since 2.2 both packages have the game's shaders built in. The file is only used
  for an effect that is not among them. [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D) installs it to `ur0:data/`
  (needs Wi-Fi).
* **Storage:** about 600 MB free on `ux0:` for `Infected.iso` (plus about 7 MB for `aot_cache_v1.bin` in Option 2, and 72 MB for the
  optional 2x HD textures). Without a texture pack the game makes sharper textures itself and keeps them in `texcache_2x.bin`, which
  grows as you play, to 256 MB at most. You can delete it at any time; **HD textures: Off** stops it.

## Optional Extras

* **HD Texture Packs (`2×` / `4×` mixed):** Built from your own disc on a PC with `tools/texpack/build_packs.sh` ([HD-TEXTURES.md](HD-TEXTURES.md)). Copy `texpack_2x.bin` (and optionally `texpack_4x_mixed.bin` renamed to `texpack_4x.bin`) into `ux0:data/infected/`. The game detects them automatically.
* **500 MHz CPU clock (recommended):** With **PSVshellPlus** installed, the game creates its own `500 MHz` profile in `ur0:data/PSVshell/profiles/INFC00001` (never overwriting a custom profile you already made). Takes effect from the next launch; Without PSVshellPlus the game runs at 444 MHz.
* **RetroFlow Launcher:** Automatically installs cover and background art into `ux0:data/RetroFlow/` on first start if RetroFlow is present and you haven't set custom art.

---

## Troubleshooting

| Message or problem | What to do |
| --- | --- |
| The app will not install or start | Turn on **Enable Unsafe Homebrew** in **Settings > HENkaku Settings**. |
| *No disc image found.* | Put your `.iso` in `ux0:data/infected/`. |
| *...is not the one this build was generated from* | You need the US release (`ULUS-10054`, 1.02) as a full `.iso`, not CSO or PBP. |
| *kubridge.skprx is required for Vita-only AOT mode.* (Option 2) | Check that `ur0:tai/kubridge.skprx` exists and is listed under `*KERNEL` in `ur0:tai/config.txt`, then reboot. |
| *No shader compiler. Optional: ...* | Normal: the shaders are built in. |
| *Low memory* or *Low video memory* | Close other apps or restart the Vita. |

For a report, leave the game with **START + SELECT + L + R** and attach `ux0:data/infected/log.txt`.

## Controls, updating and removing

* **Controls:** Left stick moves, right stick aims, **R** primary gun, **L** viral gun, rear touch upper right locks on, upper left
  boosts ([CONTROLS.md](CONTROLS.md)). Hold **SELECT + START** (or tap the top-right corner) for [Settings](SETTINGS.md); hold
  **START + SELECT + L + R** to leave.
* **Update:** install the new VPK over the old one. Saves and settings in `ux0:data/infected/` are kept. **From 2.1.1 the buttons
  have changed** ([CHANGELOG.md](CHANGELOG.md)). With Option 2, the first start after updating may take longer.
* **Remove:** delete the bubble. Deleting `ux0:data/infected/` also removes the disc image, settings and **saves**.
