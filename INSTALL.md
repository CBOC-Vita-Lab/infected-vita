# Install Infected on a PS Vita

You need a PS Vita (or PS TV) with HENkaku / Ensō and VitaShell, and your own copy of the PSP game **Infected** (US version, `ULUS-10054`, 1.02) as an `.iso` file.

Version 2.0 offers **two install options** — both run natively on the Vita's ARM CPU and SGX543 GPU at full **`960×544` + `2× Hardware MSAA` + HD `2×` textures** with **Modern Twin-Stick Controls**:

| Method | Speed on Real Vita | PC Needed? | Kernel Plugin Needed? | Best For |
| --- | --- | --- | --- | --- |
| **Option 1: PC-Built (`CBOC Vita Installer` or `infected-build`)** | **`58.8 fps`** Mission 1 · **`58.5 fps`** Heavy Horde 200% | Yes (~5–10 min once) | **None** (`core3` bundled) | Maximum 60 fps performance, zero extra plugins |
| **Option 2: Zero-PC Vita-Only AOT VPK (`infected-aot.vpk`)** | **`55.0 fps`** Mission 1 · **`55.6 fps` / `60.0` peak** Heavy Horde 200% | **No** (compiles on Vita in 10.8 s, `1.00 s` cached) | **`kubridge.skprx`** | Installing purely on the Vita with zero PC build step |

> Neither option distributes any copyrighted game code or assets. You always supply your own `Infected.iso`.

A hacked Vita is the one prerequisite: [HENkaku](https://henkaku.xyz/) or Ensō, and [VitaShell](https://github.com/TheOfficialFloW/VitaShell/releases). See [vita.hacks.guide](https://vita.hacks.guide/) for every firmware.

---

## Step 1 — Dump your disc as an ISO

A Vita has no UMD drive, so copy your disc with a PSP 1000, 2000, or 3000 running custom firmware such as [ARK-4](https://github.com/PSP-Archive/ARK-4):

1. Insert the *Infected* UMD in the PSP and connect it via USB.
2. On the PSP home screen, press **SELECT** to open the VSH menu and set **USB Device** to **UMD Disc**.
3. Open **Settings → USB Connection**.
4. Copy the `.iso` file from the drive that appears.

Only the US release works: **`ULUS-10054`, version 1.02**. CSO and PBP files are not supported.

---

## Option 1A — Easiest PC Install: CBOC Vita Installer (`58.8 fps`, No `kubridge`)

Requires Windows 64-bit, macOS (10.13+ Intel or 11+ Apple silicon), or Linux 64-bit, and ~1 GB free disk space while building.

1. Download and open the **[CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest)** (version 2.0 or newer).
2. On your Vita, open **VitaShell** and press **SELECT** (FTP or USB).
3. Pick **Infected** and select your `.iso`. The installer validates your disc immediately.
4. Click **Install**, then **Allow**. The installer downloads the builder kit once, compiles the game with **real-Vita GCC 15 PGO + LTO + `order.ld` + 169 harvested shaders (`shaders.vgxpack`)**, and sends `infected.vpk` + `Infected.iso` to your Vita.
5. Install `ux0:/infected.vpk` in VitaShell if prompted, then open the **Infected** bubble on your LiveArea home screen!

---

## Option 1B — Standalone `infected-build` (Wi-Fi FTP or USB, `58.8 fps`)

Download `Infected-Vita-builder-<your-os>.tar.gz` from the release page, unpack it, and:

* **Interactive (double-click):** double-click `infected-build` (or `Install-Infected-macOS.command` / `Install-Infected-Windows.bat`), drag your `Infected.iso` into the window, and enter your VitaShell FTP IP or drag your Vita USB drive.
* **One-command Wi-Fi install (VitaShell FTP):**
  ```sh
  ./infected-build --vita 192.168.1.50 Infected.iso
  ```
* **One-command USB install (VitaShell USB):**
  ```sh
  ./infected-build --usb /Volumes/VITA Infected.iso
  ```
* **Fast test build (`--fast`) / VPK-only update (`--skip-iso`):** add `--fast` to skip LTO + PGO + `order.ld` (~3× faster compile; full LTO+PGO is the default for maximum 58.8 fps performance), or `--skip-iso` if `Infected.iso` is already in `ux0:data/infected/`.

Then on your Vita: open `ux0:/infected.vpk` in VitaShell, press **CROSS**, and launch the **Infected** bubble.

---

## Option 2 — Zero-PC Vita-Only Install: On-Device AOT VPK (`55.0 fps` / `60.0 fps` peak)

Want to install without compiling anything on a PC? The **`infected-aot.vpk`** build (3.6 MiB) contains **zero game code** and compiles your `BOOT.BIN` directly to native ARMv7 + VFPv3-D32 + 128-bit NEON machine code on the PS Vita itself.

1. **Install `kubridge.skprx`:**
   - Download [`kubridge.skprx`](https://github.com/TheOfficialFloW/kubridge/releases) (v0.3.1+ recommended) and place it at `ur0:tai/kubridge.skprx`.
   - Add `ur0:tai/kubridge.skprx` under `*KERNEL` in `ur0:tai/config.txt`.
   - Reboot your Vita so the kernel plugin is active.
2. **Install `infected-aot.vpk`:** Copy `infected-aot.vpk` to `ux0:` and install it in VitaShell (`CROSS`).
3. **Copy your ISO:** Place your `Infected.iso` at `ux0:data/infected/Infected.iso`.
4. **Launch the Infected bubble:**
   - **First launch:** The Vita compiles all 9,577 MIPS functions directly on-device in **~10.8 seconds** using the bundled hot-function profile (`app0:aot_profile.txt`) and saves a relocatable cache to `ux0:data/infected/aot_cache_v1.bin` (`~7.0 MiB`).
   - **Every launch after:** Reloads from `aot_cache_v1.bin` in **1.00 second**!

> Developers can build `infected-aot.vpk` directly from source with `bash vita/app/build.sh --aot-only` (see [`docs/BUILDING.md`](docs/BUILDING.md)).

---

## Before the First Start

* **Shader compiler (`libshacccg.suprx`) is optional.** Version 2.0 ships all **169 harvested shaders** in a single `shader_cache/shaders.vgxpack` archive (`< 0.2 s` warm-up), so the game runs smoothly without `libshacccg.suprx`. Installing `ur0:data/libshacccg.suprx` via [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D) (requires Wi-Fi on the Vita) enables on-the-fly compilation of any rare extra shader variants.
* **Storage:** ~600 MB free on `ux0:` for `Infected.iso` (+ ~7 MB for `aot_cache_v1.bin` in Option 2, + 72 MB for optional `2×` HD textures).

## Optional Extras

* **HD Texture Packs (`2×` / `4×` mixed):** Built from your own disc on a PC with `tools/texpack/build_packs.sh` ([HD-TEXTURES.md](HD-TEXTURES.md)). Copy `texpack_2x.bin` (and optionally `texpack_4x_mixed.bin` renamed to `texpack_4x.bin`) into `ux0:data/infected/`. The game detects them automatically.
* **500 MHz CPU Clock (Recommended for locked 60 fps):** With **PSVshellPlus** installed, the game creates its own `500 MHz` profile in `ur0:data/PSVshell/profiles/INFC00001` (never overwriting a custom profile you already made). Takes effect from the next launch; Settings shows the live measured clock (`~495 MHz`).
* **RetroFlow Launcher:** Automatically installs cover and background art into `ux0:data/RetroFlow/` on first start if RetroFlow is present and you haven't set custom art.

---

## Troubleshooting

| Boot Screen Message | What To Do |
| --- | --- |
| *No disc image found* | Ensure your `.iso` is inside `ux0:data/infected/` and ends in `.iso`. |
| *not the one this build was generated from* | Confirm you have the US release (`ULUS-10054`, 1.02) and that the ISO isn't corrupted or a CSO/PBP. |
| *kubridge unavailable / RX allocation failed* *(Option 2 AOT only)* | Verify `ur0:tai/kubridge.skprx` exists, is listed under `*KERNEL` in `ur0:tai/config.txt`, and reboot the Vita. |
| *No shader compiler. Optional...* | Normal — the bundled 169 harvested shaders handle gameplay. Run ShaRKBR33D if you want live compilation for rare extra variants. |
| *Low memory* or *Low video memory* | Close background apps or reboot the Vita and launch again. |

For detailed diagnostics, hold **START + SELECT + L + R** to exit cleanly and inspect `ux0:data/infected/log.txt` (ends with `clean exit`).

## Controls, Updating & Removing

* **Controls:** Modern Twin-Stick layout is default — Left stick move, **Right stick 360° camera**, `R` fire (+ Auto-Fire), `L` lock-on/strafe, Rear Touch / L2+R2 weapon swap ([CONTROLS.md](CONTROLS.md)). Hold **SELECT + START** (or tap top-right corner) for Settings ([SETTINGS.md](SETTINGS.md)); hold **START + SELECT + L + R** to exit.
* **Update:** Install the new VPK over the old one. Saves and settings in `ux0:data/infected/` are preserved (and in Option 2, `aot_cache_v1.bin` automatically refreshes whenever the AOT compiler version updates).
* **Remove:** Delete the bubble in VitaShell (and delete `ux0:data/infected/` to remove ISO, caches, settings, and saves).
