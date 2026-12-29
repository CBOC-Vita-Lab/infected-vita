# Known Issues

Infected plays well on a Vita, but it is a young port and a few things are still rough. If you hit something that isn't listed
here, please [open an issue](https://github.com/CBOC-Vita-Lab/infected-vita/issues) and attach `ux0:data/infected/log.txt`.

## The short version

* **Performance.** The game aims for 60 frames a second. Measured on test builds of 2.2 at 500 MHz, in combat: about 57 in mission 1
  and about 55 in mission 2; the busiest moments are slower. Heavy options (pixel lighting,
  the mixed 4x texture pack, 200% enemy density) cost frame rate.
* **Later missions are not verified on a Vita.** Missions 1 and 2 are what has been measured on the console.
* **The PC-built package needs `ur0:data/libshacccg.suprx`** (install it with ShaRKBR33D). The on-Vita VPK has its shaders built in.
* **The on-Vita VPK needs `kubridge.skprx`** v0.3.1 or newer under `*KERNEL`. PC-built packages do not.
* **Lock-on needs the rear pad on a handheld.** With **Rear touch actions** off, use the **Classic** layout for lock-on on a button.
* **500 MHz takes effect from the next start** when PSVshellPlus has just been given the game's profile.
* **Visual glitches.** Thin horizontal tear lines can appear in the intro movie.
* **Safe Mode.** If a start does not reach the game, the next one can run in Safe Mode for that run: no anti-aliasing and no
  fourth core.

## If something goes wrong

Put a line in `ux0:data/infected/config.txt` (create the file if needed) to switch a feature back to the safe behaviour:

| Problem | Line to try |
| --- | --- |
| Crashes or hangs at start | `core3_unlock=0` (doesn't load the fourth-core module) |
| Crashes with no log | `log_sync=1` (saves every log line, so the cause is kept) |
| Missing or broken music | `atrac_ahead=0` |
| Slow, stuttering or white textures | set **HD textures** to Off in the settings menu, then switch Anti-aliasing to Off, then turn off pixel lighting |
| On-Vita VPK will not start | Verify `ur0:tai/kubridge.skprx` is under `*KERNEL` in `ur0:tai/config.txt` and reboot the Vita |

Delete `ux0:data/infected/settings.txt` to put every setting back to its default.

---

# Details for testers

Still open or unchecked.

## Seen on the console

* **The intro movie can show horizontal tear lines.** The movie is a 512×512 texture re-uploaded every frame; the movie decoder can overwrite the next frame while the GL thread still reads the previous one.
* **Occasional texture upload spikes.** Decoding and uploading a brand-new texture for the first time can still take a few milliseconds on cold scenes.
* **Uncached shader variants.** The on-Vita VPK ships the shaders harvested from the listed variants. Anything outside that list
  is compiled when first seen (this needs `libshacccg.suprx`) and kept in `ux0:data/infected/shader_cache`.

## Not checked on a console

* Missions after Mission 1 (the PC bot plays Missions 1 and 2; Mission 3 needs the subway and later missions have not been played end-to-end on retail Vita hardware yet).
* The mixed 4× texture pack and multi-hour continuous sessions.
* Writing save data to the memory-stick folder on `ux0:`, the touch-screen corner that opens the menu, and sound behaviour across long pauses.
* New in 2.2 and not yet tried by hand on a console: the rear-pad lock-on release, the pitch re-centring, sleeping twice in quick succession, and the screen staying on through long cutscenes.
* The PC-built 2.2 package.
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
