# Known Issues

Infected plays well on a Vita, but it is a young port and a few things are still rough. If you hit something that isn't listed
here, please [open an issue](https://github.com/CBOC-Vita-Lab/infected-vita/issues) and attach `ux0:data/infected/log.txt`.

## The short version

* **Performance.** In Version 2.0, Mission 1 runs at **`58.8 fps` avg** (`low1% = 51.6`) with `2× Hardware MSAA`, smooth `GL_LINEAR`, and HD `2×` textures on retail Vita hardware (`58.5 fps` avg in Heavy Horde 200%). The Zero-PC On-Vita AOT VPK runs at **`55.0 fps` avg** in Mission 1 and **`55.6 fps` active avg** (peaking `60.0 fps`) in Heavy Horde 200%, with a one-time ~`10.8 s` cold compile on first launch (`1.0 s` cached boots afterward). Turning on pixel lighting or the mixed 4× pack still costs extra frame time.
* **Only Mission 1 (standard 100% and Heavy Horde 200%) has been hardware-verified on a real Vita.** Later missions run on the PC build and should work, but have not been played end-to-end on a console yet.
* **Install.** The PC builder (`CBOC Vita Installer` / `infected-build`) runs on Windows 64-bit, macOS (Intel 10.13+ & Apple silicon 11+), and Linux 64-bit. If you have no PC (or an unsupported OS), use the optional **Zero-PC On-Vita AOT VPK** (requires `ur0:tai/kubridge.skprx` installed in `*KERNEL`).
  ShaRKBR33D (from **Prepare your Vita**) needs Wi-Fi on the Vita. With the 169-shader `VGXPACK1` bundle (`shaders.vgxpack`), gameplay shaders warm up from RAM in `< 0.2 s`; without it, a few rarely used effects are compiled on first sight (or skipped if `libshacccg.suprx` is absent).
* **500 MHz takes effect from the next start.** With PSVshellPlus, the first start after the game writes its profile still runs at 444 MHz; the menu says `500 MHz from the next start`.
* **Visual glitches.** Thin horizontal tear lines can still appear in the intro movie on some runs, and optional effects toggled on for the first time (pixel lighting, FXAA) compile any uncached shader variants once.
* **Zero-PC AOT requires `kubridge.skprx`.** If `ur0:tai/kubridge.skprx` is missing from `*KERNEL` in `ur0:tai/config.txt`, the AOT VPK exits with a clear on-screen message. Default static-recompiled builds (`infected-build`) do **not** use `kubridge`.

## If something goes wrong

Put a line in `ux0:data/infected/config.txt` (create the file if needed) to switch a feature back to the safe behaviour:

| Problem | Line to try |
| --- | --- |
| Crashes or hangs at start | `core3_unlock=0` (doesn't load the fourth-core module) |
| Crashes with no log | `log_sync=1` (saves every log line, so the cause is kept) |
| Missing or broken music | `atrac_ahead=0` |
| Slow, stuttering or white textures | set **HD textures** to Off in the settings menu, then switch Anti-aliasing to Off, then turn off pixel lighting |
| Zero-PC AOT VPK won't launch | Verify `ur0:tai/kubridge.skprx` is under `*KERNEL` in `ur0:tai/config.txt` and reboot the Vita |

Delete `ux0:data/infected/settings.txt` to put every setting back to its default.

---

# Details for testers

Everything still open or unchecked in version 2.0.

## Seen on the console

* **The intro movie can show horizontal tear lines.** The movie is a 512×512 texture re-uploaded every frame; the movie decoder can overwrite the next frame while the GL thread still reads the previous one.
* **Occasional texture upload spikes.** Decoding and uploading a brand-new texture for the first time can still take a few milliseconds on cold scenes.
* **Uncached shader variants.** All 169 harvested gameplay shaders are packed in `shaders.vgxpack` (`VGXPACK1`, `< 0.2 s` warm-up) with 217 pre-linked variants in `variants.txt`. Turning on optional non-default effects (such as per-pixel lighting or FXAA) may compile a few extra shaders the first time they are seen and cache them in `ux0:data/infected/shader_cache`.
* **First boot of the Zero-PC On-Vita AOT VPK.** Compiles all 9,577 MIPS functions directly on the Vita in ~`10.8 s` and writes a relocatable `7.03 MiB` cache (`ux0:data/infected/aot_cache_v1.bin`); every subsequent launch loads the cache in `1.0 s`.

## Not checked on a console

* Missions after Mission 1 (the PC bot plays Missions 1 and 2; Mission 3 needs the subway and later missions have not been played end-to-end on retail Vita hardware yet).
* The mixed 4× texture pack and multi-hour continuous sessions.
* Writing save data to the memory-stick folder on `ux0:`, the touch-screen corner that opens the menu, and sound behavior across long pause intervals.
* Other firmware versions for the fourth-core unlock module (`vita/core3/`). Verified on firmware 3.74; firmware 3.60–3.73 use the same hook pattern with boot-guard auto-disable (`core3_unlock.pending`) on failure.

## HD movies are experimental

`gfx.hd_movies` is **off by default** and the 18 replacement movies are not part of this repository (you make them from your own disc with
`tools/hdmovies`). The decoder is the Vita's hardware H.264 decoder (SceAvcdec); in the Vita3K emulator its sysmodule does not load and the
game falls back to the original movies, and with an emulator-only switch the colours were wrong (green and magenta) until a fix to how the output
is read as a texture. The feature has not been run on a console. If you turn it on and the movies look wrong, turn it off again.

## The bot

`bot=1` and `bench=play` play **mission 1 only**. While the bot is on your own buttons are ignored (START + SELECT + L + R still ends the game).
They exist for repeatable speed tests, not for play.

## Tests and tooling

* `recomp/tests/run_synth.sh` does not build against the current PortableKit (a linkage clash in `difftest.cpp` and a private method); the
  harness needs porting to the current API.
* One PC test, `kernel_tests_13` ("pause scope, realtime clock"), is timing-sensitive and can fail on a loaded machine.
* The Vita3K emulator process crashes after "Game closed", and rarely died in mission 1 after the HD textures setting was changed from the menu
  on a heavily loaded host; both are emulator-side and have not been seen on a console.
* The documents in `docs/history/` were written while the work happened; their file paths and some of their statements are as of the day they were
  written. `docs/STATUS.md` and this page are kept current.

## Smaller things

* Enemy density applies at the next mission load. View distance is subtle in mission 1 (a closed street).
* The radar texture changes colour all the time; with HD on it is rebuilt a few times and then shown as the original until it is quiet.
* Only the **US version 1.02** (ULUS-10054) is supported. Other versions are refused with a message.
* The full 4x pack (274 MB) is for the PC only: it does not fit the Vita's texture memory. Use the mixed 4x pack.
