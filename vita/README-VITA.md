# Infected for PS Vita (native port)

A native PS Vita build of the PSP game Infected (ULUS-10054, version 1.02). The game's MIPS code is recompiled ahead of time to ARM
(the "lean" library inside the VPK), the PSP's system calls are re-implemented on top of the Vita's, and the PSP's graphics chip is
translated to OpenGL ES 2 on vitaGL. **The game itself is not in the VPK**: you bring your own disc image.

This build has everything together: the in-game **settings menu** (texture filter, mipmaps, anti-aliasing, pixel lighting, effects
resolution, frame limit, FPS counter, CPU clock, **enemy density** and **view distance**), **HD texture packs** (a 2x pack and a
mixed 4x pack), the render thread on its own core, and (when the build is given a shader cache: `build.sh --shader-cache`) a shipped set of compiled shaders. It has run in the Vita3K emulator from the logos to
mission 1 with the menu and the HD packs in use (see "What was and was not verified"), and has run on a real Vita since 10 October 2026 (mission 1, capped at 30 fps).
The documents for people who run it are `INSTALL.md` (the three steps, at the repository root), `SETTINGS.md` (every option) and `KNOWN-ISSUES.md`.
The hand-off documents of the first release candidate (a hardware test sheet, a change list) are kept in `docs/history/release-candidate/`, and
`vita/release/make_release.sh` assembles a private release folder. `SETTINGS-DEV.md` (next to this file) has the
developer side of the settings: pack memory, the palette watch, what was and was not checked. The benchmark modes at the end exist so that real-hardware numbers can come back.
The play-through **bot** (`bot=1`, off by default) and `bench=play` are described there too.

## What you need

* A PS Vita or PS TV with custom firmware (HENkaku / ensō), taiHEN and VitaShell.
* **`libshacccg.suprx` in `ur0:data/`** (that is, `ur0:data/libshacccg.suprx`): the Sony shader compiler, installed from your own
  console's firmware with one of the usual community installers. vitaGL compiles the game's GLSL shaders with it at run time. Shaders
  that are already compiled (a VPK built with `--shader-cache` carries them packed in `shader_cache/shaders.vgxpack`; without one, or for anything else, the Vita compiles each shader when it is first drawn and keeps the result in `ux0:data/infected/shader_cache/`)
  do not need it, but the first run of a shader that is not in the cache does. Without the module the game starts, and the
  boot screen says so.
* Your own dump of Infected (US, ULUS-10054, 1.02) as an ISO. The build refuses any other executable and says what it found.
* About 600 MB free on `ux0:` for the ISO, plus 72 MB (2x pack) and/or 102 MB (4x pack) if you use HD textures, and some tens of MB for the shader cache, saves and log.

## Install

**`INSTALL.md` has the three steps** (install the VPK, copy your ISO into `ux0:data/infected/`, open the bubble). Any file name ending
in `.iso` works there. The rest of this section is the detail for people who build the package or drive the console from a PC.

* The VPK carries the bubble's artwork and a RetroFlow cover and background. All of it is original artwork drawn by `vita/assets/gen_bubble.py`
  (nothing from the game). At the first start the app copies the cover and background to `ux0:data/RetroFlow/COVERS|BACKGROUNDS/Homebrew/`
  when RetroFlow is installed, and never replaces a picture that is already there.
* Over FTP with vitacompanion: `curl -T infected.vpk ftp://<vita-ip>:1337/ux0:/infected.vpk`, then install from VitaShell; the ISO the same way to
  `ux0:/data/infected/`. `echo "launch INFC00001" | nc <vita-ip> 1338` starts the game, `echo destroy | nc <vita-ip> 1338` closes it.
* HD textures (optional): `texpack_2x.bin` (about 72 MB) and/or the mixed 4x pack (about 102 MB; **it must be called `texpack_4x.bin`
  on the Vita**, rename `texpack_4x_mixed.bin` when you copy it) go to `ux0:data/infected/`. Do not use the 274 MB full 4x pack: it
  does not fit the Vita's texture memory. They are not part of the VPK. The game uses them as soon as they are there (settings menu, row
  "HD textures"; "Automatic" picks the 2x pack). `SETTINGS.md` and `SETTINGS-DEV.md` have the details and the memory advice.
* `ux0:data/infected/config.txt` is optional (see below).
* **Your own art instead of ours.** `vita/assets/art_from_disc.py Infected.iso art/ [screenshot.png]` makes the bubble pictures
  (`art/livearea`) and a RetroFlow cover and background (`art/retroflow`) from your own disc image. Build with
  `vita/app/build.sh --art art/` to put them in the package. They stay on your machine; do not publish them.
  `vita/vita/assets/art_from_image.py IMAGE art/` does the same from any picture you provide (fan art, a poster; `--cover`, `--background` and
  `--focus` pick the pictures and the crop). Keep such pictures and the output out of git. `vita/app/build.sh` without `--art` draws the original artwork.

### First run on a real console (five minutes)

1. Install the VPK, copy the ISO (and, if you want to try them, the packs).
2. Start "Infected" and play **about one minute of mission 1** with the default settings (skip the movies with CROSS, choose a new game, start mission 1).
3. Leave with **START + SELECT + L + R** (hold for a second).
4. Copy **`ux0:data/infected/log.txt`** off the console and send it with a line on how it felt (smooth, stuttering, anything wrong in the picture).

That is enough to learn whether the port runs at all and how fast. `docs/history/release-candidate/HARDWARE-TEST.md` (the original test sheet) then goes through the costly options one at a time with `bench=play`.

The first start shows a boot screen (arena, executable, system), then the game's logos and movies. During the logos the game prepares
the shader programs the package lists (about 1.5 s the first time; kept in `shader_cache` for later starts).

## Controls and leaving the game

The Vita's buttons are the PSP's. The game's own menus work as on the PSP (CROSS to confirm; the intro movies can be skipped with CROSS).

* **Exit**: hold **START + SELECT + L + R** for about one second. The game stops, the log is flushed and the process ends ("clean exit" in `log.txt`).
* If the game has stopped reading the pad (a hang), holding the same four buttons for three seconds ends the process from a watchdog
  thread.

## The settings menu

Hold **SELECT + START** for half a second (or tap the **top-right corner of the touch screen**) while playing. The game pauses, a menu with
four pages (Graphics, Performance, Controls, General) opens; UP/DOWN choose a row, LEFT/RIGHT change it, L/R switch page, CIRCLE or START close it.
Enemy density and view distance are on the Performance page: view distance changes at once, enemy density at the next mission.
The choices are saved in `ux0:data/infected/settings.txt`. SELECT + START together with L or R is not the menu (that is the way out
of the game). `SETTINGS.md` lists every option, what it costs and which ones need a restart.

### Settings from version 1.0

The menu of 1.0 wrote **every** row to `settings.txt`, so a player who only opened the menu has `gfx.antialiasing=off` in the file, the same as one who chose it.
Version 1.1 has anti-aliasing **Auto** as its default. At the first start of 1.1 (`aa_auto.done` records that it ran), a `settings.txt` in which *every other
row is at its default* has no choice in it, and its Off becomes Auto (`log.txt`: `settings: gfx.antialiasing off in settings.txt was the old default; it is now Auto`).
A file in which anything else was changed keeps its Off, and so does a real FXAA or MSAA choice: the Off may have been chosen. (`gfx.antialiasing=off` in
`config.txt` still decides for the run.)

## Where things are (`ux0:data/infected/`)

| Path | What |
| --- | --- |
| `Infected.iso` | the game disc (yours) |
| `config.txt` | optional settings of this port (below); read once at start |
| `settings.txt` | the port's user settings (`key=value`), written by the in-game settings menu (every option of `SETTINGS.md`; it writes every row, chosen or not); delete it for the defaults |
| `cpu_clock_500.done`, `aa_auto.done` | markers: the start that moved an old 1.0 `perf.cpu_clock=444` to 500 MHz, and an untouched 1.0 `gfx.antialiasing=off` to Auto (see "Settings from version 1.0" below). Delete one to run its check again |
| `texpack_2x.bin`, `texpack_4x.bin` | optional HD texture packs (yours to copy; the menu row "HD textures" turns on when one is there). `texpack_4x.bin` is the **mixed** 4x pack (about 98 MB) |
| `log.txt` | the log of the **last** run (rewritten each start); send it with any report |
| `ms0/PSP/SAVEDATA/ULUS10054xxxx/` | the game's save data (the PSP memory stick is emulated by the folder `ms0/`); a copy of a PSP save folder dropped in works |
| `shader_cache/v3/{v,f}/XX/<hash>.gxp` | compiled shaders, one file per GLSL source (`v2/` is the 1.0 build's: the two sit side by side) |
| `dumps/` | GE dumps for `bench=ge_replay` (below) |
| `pad.script` | optional scripted input (`pad_script_file=pad.script`) for unattended runs |

If a save is missing, the game's own "Auto Load" screen reports that no data was found and goes on to a new game, as on a PSP.

## config.txt

One `key=value` per line, `#` or `;` starts a comment. Every key is also an environment variable `INFECTED_<KEY>` for desktop and emulator work.
Everything has a default; the file is only needed to change something.

| Key | Default | Meaning |
| --- | --- | --- |
| `threaded_renderer` | `1` | `0` runs the game, display lists and drawing on one core as in the first build. The user-facing switch is `perf.threaded_renderer=split/on/off` in `settings.txt` (the menu's Renderer thread; the Vita's default is Split); this key overrides it with on or off (restart needed) |
| `log_sync` | `0` | flush `log.txt` after every line (slower; use it to find a crash) |
| `log_async` | `1` | `log.txt` is written by a thread of its own (core 2, lowest priority): callers copy their line into a 256-line queue and go on; a full queue drops the new line and says so (`[log] N line(s) dropped`). `0` writes in the caller (as before). `log_sync=1` always writes in the caller. The `[stab]` line shows `log async queued= dropped= maxq=` |
| `stdio_lock`, `fopen_lock` | `1`, `1` | one lock around the C stdio writes (`printf`, `fprintf`, `fwrite`, ... from the audio, GL and guest threads shared newlib's `FILE` and could corrupt the heap) and around `fopen`/`freopen`/`fclose` (two threads could be handed the same free `FILE`). Applies to every caller, libraries included (`--wrap` at link time). The `[stab]` line shows `stdio locked= opens= wait<=us openhold<=us`. `0` takes the lock off |
| `power_tick` | `1` | `sceKernelPowerTick`: the display is kept awake in live gameplay, movies, loading and under the bot or a pad script, and may dim in menus, pause and the settings menu. The game's own tick only holds off auto suspend. `0` leaves the console's timers alone. `[stab]`: `power ticks=` |
| `resume_handling` | `1` | a power callback; after the console slept: the ARM clock is put back and measured, core 3 is probed again, the audio port is checked and opened again if dead, the disc image is opened again before its next read, and a file the app reads (HD movies, HD textures) whose read fails is opened again once (`file: ... read failed, opened again`). Log: `suspend N`, `resume N: ...`; `[stab]`: `suspends= resumes= clock_after=` |
| `audio_fade`, `audio_cushion` | `1`, `1` | a gap in the audio (the device wanted more than the game had written) is run down from the last sample over 2 ms and the sound after it comes in from zero, instead of a click; a gap under 250 ms counts as an underrun and makes the margin a restarted sound starts ahead of the device 20 ms longer (up to 128 ms; 20 ms shorter after every 30 s without one). `[stab]`: `audio underruns= cushion=`, and `underruns=` of the `[stat]` line |
| `audio_retry` | `1` | when `sceAudioOutOutput` fails (sleep, Home) the port is released and opened again and the period is played once more; `[stab]`: `port_reopens=` |
| `core3_retries`, `core3_watchdog` | `20`, `1` | the probe of core 3 is tried up to 20 times (25 ms apart); the audio pump on core 3 reports periods that come three times too late (`core3 watchdog:` lines) and moves to core 2 after three in a row |
| `boot_guard` | `1` | Safe Mode (no MSAA, no fourth core, no cached stream, no render arena for that run) after a start that did not reach the 120th frame; runs that ended during the first AOT compile need three in a row |
| `fatal_wait` | `1` | the error screen waits for START; `0` shows it for three seconds then exits |
| `watchdog` | `8` | seconds without a flip before `[watchdog]` lines are logged (0 = off) |
| `clocks` | `1` | set CPU/GPU/bus to the maximum clocks, and keep the PSVshellPlus 500 MHz profile (`ur0:data/PSVshell/profiles/INFC00001`) in place for `perf.cpu_clock` (a change acts from the next start; `log.txt`: `500 MHz from the next start`, `PSVshellPlus profile ... written`; a profile of your own is left alone) |
| `hud` / `overlay` | `0` / | on-screen status text; `overlay=cpu` or `composite` |
| `trace_hle=N` / `hle_top=N` / `dump_threads=N` / `stats_hle=1` | off | diagnostics (first N system calls, the N most called ones each second, a thread table every N seconds, timing of system calls) |
| `verify_iso=1`, `iso_sha256=<hex>` | off | hash the whole ISO at start and compare |
| `pad_script_file=pad.script` / `pad_script=...` | none | scripted input |
| `gl_msaa` (0/2/4), `gl_vsync` (1), `gl_buffers` (3) | | vitaGL display setup |
| `gl_ram_pool_mib` (32), `gl_circular_pool_mib` (8 with the cached stream, else 16), `gl_cdram_pool_mib` (rest of CDRAM), `gl_vdm_kib`, `gl_vertex_kib`, `gl_fragment_kib`, `gl_usse_kib` | | vitaGL memory pools (0 = vitaGL default) |
| `gl_shark_opt` | `3` | shader compiler optimisation level (1 in Safe Mode) |
| `gl_specialize` | `1` | each draw's texture function, alpha comparison, blend fix-up and light shapes compiled into its shader program (short programs on the Vita's GPU); `0` goes back to programs that choose them per pixel |
| `gl_rt_scenes`, `gl_rt_scenes_fbo` | `4`, same | scenes per frame the render targets are created for (vitaGL `vglSetupRenderTargetScenesNum`; its own default is 1); `0` = that default. Unmeasured on the console |
| `gl_compact_vertices` | `1` | 3D draws are written without the vertex fields their shader does not read (24 or 36 bytes a vertex instead of 40); `0` writes the whole vertex. Same pictures on the PC replay; unmeasured on the console |
| `gl_scratch_buffers` | `1` | draw from vitaGL's per-frame GPU memory instead of client arrays (no per-draw copy and index scan); `0` turns it off |
| `gl_vgl_skip_redundant` | `1` | vitaGL leaves out GXM program, texture and vertex-stream calls that set what the draw before set (our vitaGL patch 0003). Measured: vitaGL's draws 4.2 ms a frame against 4.6-7.4, fps within the run-to-run spread (31.5 against 30-31), pictures right. `0` sets everything for every draw |
| `gl_prep_offload`, `gl_prep_stream_on_walker` | `2`, `1` | core 2 prepares each draw and writes its vertices, so the GL thread on core 1 only links them: 30.5 -> 22 us a draw on the console. `0` = the GL thread does all of it. `gl_prep_verify=1` compares the two (slow) |
| `gl_memo` | `1` | the state derived for a draw is used again for the next draw that has it (most of a frame), and a draw that differs only in its texture sets only the texture. Same pictures on the PC replay; unmeasured on the console. `0` derives each draw anew, `gl_memo_verify=1` compares the two (`[glmemo]` line, slow) |
| `ge_prep_stage` | `1` | the draws are prepared on core 3 instead of core 2 (`[prepstage]` line): 49 -> 55 fps in mission 2 on the console. Without a usable fourth core, core 2 does it as before |
| `ge_draw_runs` | `8` | how many draws in a row are handed to the GL thread at once; `1` = each on its own. Unmeasured on the console |
| `gl_mapped_draw` | `1` | meshes that lie in GPU memory are drawn with one vitaGL call instead of three (our vitaGL patch 0020); `0` uses the three |
| `gl_unihist` | `0` | `1` looks each uniform block up among the earlier ones of the scene (it found 7 %) |
| `gl_prof` | `0` | `16` times every 16th draw and prints `[glprof]` and `[glprof2]` once a second: where the GL thread's time goes |
| `walk_merge` | `1` | neighbouring draws that differ only in their matrix become one GL draw |
| `gl_blend_elide` | `1` | a draw whose blend cannot change the colour (SRC_ALPHA/ONE_MINUS_SRC_ALPHA with the alpha always 255, or ONE/ZERO) is drawn with blending off: same picture, less work for the tile GPU. Exact rules only (no rounding); `0` blends as before. `[perf]` shows `blend draws N, off M (K kpx)` |
| `gl_alpha_census` | `1` | counts (never reorders) alpha-tested draws that come before an opaque draw over the same area: `[perf]` `discard-before-opaque N (K kpx)`. `0` stops counting |
| `gl_target_precreate` | `1` | every render target and post-effect texture (FXAA, the 85% scene twin, post effects) is made when the display target is, not at first use; a target that cannot be made logs one line and the effect is skipped. `[gl] made late` names anything made during play. `0` makes them on first use |
| `gl_warm_check` | `1` | at the end of the start-up warm-up: `[gl] warm-up check: OK` or `INCOMPLETE` (every program of `shader_cache/variants.txt`, the FXAA fast, scene-scale and blend-elide programs was linked from the cache); a shader compiled on the device logs `[gl] shader compiled on the device`, and one linked during play `[gl] program linked during play`; `[perf]` shows `late: shaders N targets M` |
| `gl_vgl_gc_pause_ms` | `16` | after a failed GPU allocation vitaGL waited a whole second (up to four times) for its garbage collector (our vitaGL patch 0005); now it waits at most this many milliseconds, leaving as soon as the cycle is done. `0` keeps the second |
| `gl_scene_depth_trim` | `1` | a framebuffer scene that starts with a full depth clear skips loading the old depth (our vitaGL patch 0007). The release vitaGL never loads depth, so here it only counts (`[vgl] depth ... trimmed=`) |
| `gl_scene_mask_skip` | `0` | experiment, off: leaves out the full-target mask-update draw at the start of a scene without scissor. Not proven picture-safe; compare on the console (`[vgl] mask quads skipped=`) |
| `gl_timing=N`, `gl_gpu_timing=1` | off | every N frames a `[gl-time]` line: where the GL thread's time goes (`submit()` as a whole with the `append` into scratch memory and the `flush` inside it, draws, uploads, read-backs, present; the extra clock reads cost about 3 ms a frame); with `gl_gpu_timing` the present also waits for the GPU, which shows its backlog |
| `gl_fill_test=1`, `gl_null_draw=1` | off | bottleneck tests: every draw cut to 2x2 pixels (no fill or shading left), or no draw calls at all |
| `gl_display_scale_percent` | `0` | the display drawn at this percentage of the PSP's size (150 = 720x408); `perf.resolution` in the menu sets 150 |
| `ge_split` | from the menu | `1`/`0` overrides the menu's Renderer thread = Split (the default on the Vita): display lists and vertex decoding on core 2, the GL calls on core 1. Mission 1 with the bot: 29-31 fps split, 25 with one renderer thread |
| `ge_split_slots`, `ge_split_presents_ahead` | `1024`, `1` | the split's draw ring and how many presents the walker may be ahead of the GL thread (more of either measured no faster) |
| `ge_split_early_sync` | `0` | `1`: a GE job counts as done once the walker is through it, not once it is drawn, so the game's `sceGeDrawSync` waits less. Measured slower (27 against 30 fps: the GL thread, already the busiest, then runs at 100 %) and a texture the game rewrites right after the sync may show its new contents a frame early |
| `native_fns` | `1` | AOT build: the game's hottest loops run as NEON code (`port/host/infected_native.cpp`) with the original as fallback; `0` turns all of them off. Single ones: `native_outcode` (culling and list building of the triangle draws), `native_skin` (skinning), `native_matrix` (4x4 product and the bone palette), `native_sprites` (sprite vertices), `native_collision` (ray against the collision grid). Each is guarded by a hash of the game's function, so another disc revision keeps the original. Changing a switch compiles the game again once at the next start. `[native]` in `log.txt`: `name handled/original` |
| `late_delay_skip` | `1` | the 0.3-0.9 ms the game sleeps in every frame are left out when the frame is already late and no other thread wants to run; the frame limit and the game's speed are untouched. `[native]`: `late delays skipped=N (ms)` |
| `atrac_ahead` | `1` | the game's ATRAC3plus music and voice: the frame after the one the game just took is decoded on the helper core (core 3 when the system lets the game use it, else core 2) while the game runs on, so the next request only copies samples (about 3 ms a frame was spent decoding on the game's core in mission 1). Same samples as decoding in place (83,709 requests compared on the PC); unmeasured on the console. `0` decodes on the game's core as before |
| `gl_alpha_elide` | `1` | the alpha test of a draw whose fragments cannot fail it (every alpha 255: opaque vertices or material, an opaque texture) is dropped, so its program has no `discard`; same pictures (PC replay); `0` keeps every test. Unmeasured on the console |
| `gl_alpha_elide_range` | `1` | with `gl_alpha_elide`: the wider rule, alpha bounded as an interval (a constant fade of an opaque texture passes "greater than 0" too); `0` goes back to "every fragment at alpha 255" only |
| `gl_fxaa_quality` | `fast` | the FXAA pass (Anti-aliasing FXAA, and Auto when it is on): `fast` is 5 texture reads for a flat pixel and 7 for an edge pixel, `high` the first version (9 for every pixel, 4 of them dependent). The fast one is not yet measured on the console |
| `gl_aa_auto` | `1` | what the menu's Anti-aliasing **Auto** does: `1` FXAA while the renderer has room for it and off while it does not (below), `0` Auto means Off (the behaviour before Auto existed), `2` Auto means FXAA always (to compare). `gfx.antialiasing=off` (or `fxaa`) fixes the menu row itself |
| `gl_aa_auto_retry_s`, `gl_aa_auto_need_idle_us` | `10`, `3000` | Auto's quiet time before FXAA is tried again after going off (seconds), and how long the GL thread must sleep per frame for want of work (microseconds) for FXAA to be tried. A try that fails within 6 s doubles the first (up to 80 s) and raises the second (up to 9000) |
| `gl_scene_scale` | `1` | the last rung of Auto: when FXAA is already off and the GPU still cannot keep up, the 3D scene is drawn at `gl_scene_scale_percent` of the display size and enlarged before the HUD (HUD and menus stay full size); back to full size after the same quiet time as FXAA. `0` never, `2` always (to compare) |
| `gl_scene_scale_percent`, `gl_scene_scale_retry_s`, `gl_scene_scale_need_idle_us` | `85`, `10`, `3000` | the size of the scaled scene, and the back-off and headroom rules of that rung (same meaning as the `gl_aa_auto_*` pair) |
| `hd_recolour_dxt`, `hd_recolour_check` | `1`, `0` | recoloured HD textures are kept as DXT1/DXT5 (8 times smaller than RGBA8) instead of RGBA8; `0` restores RGBA8. `hd_recolour_check=1` logs the PSNR of each encode |
| `io_cache`, `io_cache_mb`, `io_cache_ahead`, `io_cache_worker` | `1`, `8`, `4`, `1` | disc reads go through a cache of 64 KiB blocks (`io_cache_mb` MiB, least recently used out first) that has its own file handle, and a worker thread (on core 3 when the application may use it, else core 2, at low priority) reads blocks ahead of a sequential reader (`io_cache_ahead` blocks) and where the game's own UMD read-ahead command says it will read soon. The bytes are the file's. Reads of 1 MiB or more skip the cache. `io_cache=0` reads the disc as before (one seek and read on the game thread); `io_cache_worker=0` keeps the cache and drops the read-ahead. A failed read is tried once more after the file was opened again |
| `ui_boot_art` | `1` | the start-up and error screens are drawn on the disc's own pictures: `PSP_GAME/PIC1.PNG` (480x272, enlarged to 960x544 with a bicubic filter, dimmed) and `PSP_GAME/ICON0.PNG` (144x80, enlarged 2x, as the logo). They are read from the disc image after its `BOOT.BIN` was checked and cached in `ux0:data/infected/art/boot_art.bin`, so the next start shows them at once. Nothing of the game is in the package. No disc image yet, or a disc without those files: the text-only screen. `0` always text only |
| `present_vblank_lock` | `0` | with a 30 frames a second cap (the menu's Frame cap) every present is held for two display vblanks (vitaGL's swap interval 2) instead of one, so pictures cannot come at 1-3-2 vblank spacings. Off until the console shows it helps (below). At the 60 cap it changes nothing |
| `gl_ui_upscale` | `1` | small HUD textures that look like pixel art are enlarged by MMPX once, so the HUD is not blurred at 960x544; `0` leaves them alone |
| `gl_prewarm` | `1` | the shader programs earlier runs used (and the FXAA program, when FXAA or Auto may use it) are linked while the renderer has nothing to draw (the logos); `0` links every program at its first draw |
| `gl_skip_invisible` | `1` | draws whose every fragment has alpha 0 and that then change nothing (a sprite or effect faded out) are not sent to vitaGL. About 2 draws a frame in the mission-1 replay, pictures identical; `0` draws them |
| `hd_async` | `1` | HD replacement textures are read from the memory card by a thread of their own; the original is drawn until the replacement arrives (a frame or two). `0` reads them on the GL thread as before: every HD texture from its first frame, and a 5-60 ms hitch each time a new one appears |
| `cost_probe` | `1` | the start-up `costs:` line (what a clock read, an event signal, a mutex and `thread_local` cost on this console; a few ms) |
| `gl_<name>` | | any renderer setting (`gl_quad_clear`, `gl_trace`, `gl_merge`, `gl_texture_budget_mb`, `gl_stats_every`, ...) |
| `gfx.<name>` / `perf.<name>` | | developer override of a menu option (`gfx.texture_filter=original`): decides for the run, the menu cannot change it, never saved |
| `hd_budget_mb` | per mode | GPU memory (MB) the HD replacement textures may use, for either pack |
| `hd_budget_2x_mb`, `hd_budget_4x_mb` | `32`, `48` | the same per pack; `hd_budget_mb` wins over both |
| `hd_stale_frames` | `600` | a replacement texture not drawn for this many frames is released when the HD budget is over 85 % spent |
| `hd_trace` | `0` | log every HD texture level as it is uploaded (large log) |
| `tune_log=1`, `tune_cells=N`, `tune_pools=N` | off | the gameplay options' log lines: every change of enemy density / view distance, the enemy cap of each area and the object pools every N frames (`[tune]`, `[cells]`, `[pool]`) |
| `prewarm_shaders` | `0` | build every shader variant at start (fills `shader_cache/`; a VPK built with `--shader-cache` already ships them) |
| `bench`, `bench_flips`, `bench_from`, `bench_dump`, `bench_report` | off | benchmark modes (below) |
| `bench_seconds`, `bench_interval` | `420`, `10` | `bench=play`: the longest run (seconds of play) and the seconds between `[play]` lines |
| `ms_dir` | `ms0` | the folder under `ux0:data/infected/` that is the memory stick. With `bot=1` it is `ms0_bot`, so a test never writes to the player's saves; copy the test profile (`bench_profile_ms0`) there first |
| `bot`, `bot_params` | off | the play-through bot (`bot=1`); `bot_params=k=v,k=v` are its parameters (`tools/bot/README.md`: `approach`, `lock`, `phase`, `retry`, `fresh`, ...); `bot_observe=1` only logs `[bot] event` lines |

## Reading log.txt

* Start of the file: build date, config actually used, the settings list (the HD row reads `usable` when a texture pack is in the data folder, `greyed: No texture pack installed.` when none is), memory line (`mem user_free=... heap=.../...`), `shader cache: N shipped file(s) copied`,
  the ISO check, `threaded renderer: guest executor on core 0, GE thread on core 1` (or `off`), and `[gl] program ... linked`
  lines (one per shader variant as the game first uses it, with the number of variants so far).
* `[vgl] scenes display=.. fbo=.. begin_ms=.. | mask quads .. | depth .. | shaders cache=.. compiled=.. failed=.. | alloc_fail=.. gc_pauses=..`: once a second, vitaGL's own counters since the start (patches 0005-0007): scenes begun and the time beginning them, mask-update draws, shaders from the cache against compiled on the device, failed GPU allocations and the garbage collector waits. If a scene cannot begin after eight tries the log has `GL: FATAL sceGxmBeginScene refused` and the app returns to the home screen instead of freezing.
* Near the start, `[gl] speed features: specialize=1 alpha_elide=1/1 skip_invisible=1 compact_vertices=1 vgl_skip_redundant=1 scratch_buffers=1 merge=1 ui_upscale=1 prewarm=1 fxaa_quality=fast aa_auto=1`: the drawing speed-ups as this run has them (the player build has all of them on; a `0` means a `config.txt` line turned it off). `[gl] warm-up: the FXAA program is ready, N ms` says the Auto/FXAA shader was made during the logos.
* `[aa] auto: fxaa off (gpu late: frame 52.1 ms, present 9.3 ms, gl lag 15.2 ms, skipped 0; next try in 10 s, room needed 3.0 ms) [change 1]` and `[aa] auto: fxaa on (quiet and the gl thread has room, last frame 33.4 ms) [change 2]`: Auto's decisions (anti-aliasing Auto only). A few lines at the start of a mission are normal; a stream of them (more than a few a minute) is a scene the GPU cannot afford with FXAA, and a sign to look at `[stat]`'s `aa=` figures.
* Once a second: `[stat] ... t=61s flips=3571(+30) presented=30 frame=33.6ms ge=split:walk 73% gl 89% | ms/frame guest=22.4 hle=off gewalk=24.7 (vertex=N.N) glsubmit=0.0 present=1.7 decode=0.2 decode_bg=3.0 audio=0.5 io=0.0 idle=7.5 (gesync=8.4 flipwait=0.0) | splitwait=0.0 walkidle=9.2 glidle=3.7 | draws/f=719 gl_draws/f=383 | switches/s=... | audio q=... underruns=0(+0)`.
  `flips(+N)` is the game's frames in the last second. `decode=` is audio decoding on the game's thread, `decode_bg=` what was decoded ahead on another core. `ge=split:walk 73% gl 89%` is how busy the two renderer threads were
  (a thread is busy whenever it is not asleep: `walkidle`/`glidle` are their sleeps, `splitwait` the walker waiting for the GL
  thread); with one renderer thread it reads `ge=thr:NN%`, with `threaded_renderer=0` `ge=inline:` (gewalk/glsubmit/present are
  then part of the frame). `guest` is the game's own busy time: the frame less what it slept (`idle`), of which `gesync` waited in
  `sceGeDrawSync`/`sceGeListSync` for the renderer and `flipwait` at a flip for a renderer frames behind. The thread nearest 100 %
  is the bottleneck. `(vertex=N)` is the part of `gewalk` spent decoding (and skinning) the draws' vertices; it is already inside `gewalk`, not beside it.
  After `ss=`/`aa=` the line has `| ioc=hit 31 miss 2 wait 0 pf 18 err 0` (the disc cache, this second, in 64 KiB blocks: found, read by the game thread, found being read by the worker, read ahead by the worker, failed even after a reopen; absent with `io_cache=0`; `io=` is still the game thread's milliseconds per frame in disc reads) and `| pace=0/29/1/0 lock=1`: presents of this second that came 1, 2, 3 or 4 or more display vblanks after the one before, and the swap interval in use (`lock=2` is `present_vblank_lock`). Every 10 s the log also gets `[pace] 10.0s: 299 presents, vblanks between presents: 1:0 2:290 3:9 4+:0 (same vblank:0) mean 2.03, swap interval 1`.
  With anti-aliasing Auto the line ends with `| aa=auto:on(off 1, on 1)`: FXAA on or off now, and how many times Auto has switched it off and back on since the start. While the last rung of Auto is in use (`gl_scene_scale`, not `0`) the line also has `| ss=full(down 0, up 0, 0 frames)`: whether the 3D picture is drawn at the smaller size now (`scaled`) or at full size (`full`), how often Auto went down to the smaller size and back, and how many frames were drawn small.
  `[split] walker on core 2, GL on core 1; 1024 draw slots, ...` once at start says the split is running, and
  `[split] thread_local storage is shared between threads` would mean a build whose C++ runtime is single-threaded (VITAGL_NOTES.md section 4).
  `[gl-time] slow texture upload 11.2 ms: 0x... 256x128 format 5 ... | HD replacement ... | pack read 0.0 ms, GPU waits 0.0 ms`: an upload that
  took more than 3 ms (a hitch), each texture at its 1st, 2nd, 4th, 8th... slow upload.
  `[stat] mem ...` every minute: free user memory and the newlib heap. `[gl] textures: ...` (every `gl_stats_every` flips, default 1800, about 30 s):
  textures cached by the renderer and, for the HD pack, how many replacements and how many KiB are on the GPU (resident, peak).
* `[watchdog] no flip for N s ... last HLE import X ... guest pc 0x...` means the game stopped flipping. `0x...` can be turned into a
  function with `arm-vita-eabi-addr2line -e infected.elf 0x...`.
* `quit requested from the pad`, `runtime stopped: ...`, `clean exit` end a normal run. `FATAL:` lines come with an error screen.
* `[savedata]` lines show save loads and writes with their paths.

## Present pacing, and the A/B session

`[pace]` and `pace=` measure what the display shows, whatever the game thinks it did: at every present (`vglSwapBuffers` returned) the platform reads the display's vblank counter and counts the vblanks since the present before. A 30 fps game on a 60 Hz display should show `2` every time. 3s mixed with 1s are the uneven 30 (a 33 ms picture between 50 ms ones). Measured at the time the swap returns, which with the display queue full is when a buffer came free; a swap that waits for the GPU shows as a 3 or 4+ and so does a slow frame, so read it beside `frame=`.

What the console session should compare (`present_vblank_lock=0` against `1`, with the menu's frame cap at 30, in mission 1):
* the `[pace]` lines: with `0`, how many `1` and `3` there are per 10 s; with `1` there should be none (the swap waits two vblanks), and `4+` must not grow (a frame that missed its two vblanks);
* fps median, p5 and the 1 % low of `bench=play` (the A/B runner below), and how it feels: judder in pans of the camera;
* the input: `lock=2` adds up to one vblank of delay to a present that missed its slot. If the fps median drops by more than the noise, leave it off.
vitaGL at the pinned commit (`e119b3e`) keeps one swap interval for its display queue thread (`sceDisplayWaitVblankStartMulti(interval)` after each frame is shown); `eglSwapInterval(display, n)` sets it (the display argument is unused), `vglWaitVblankStart(true)` is the same as 1.

`vita/tools/ab_session.sh` is the unattended A/B session for one visit to the console (the Mac's bash, curl and python3; vitacompanion running; the game, a disc image and the bot's memory-stick profile in place):
```
vita/tools/ab_session.sh --vita 192.168.1.50 --rounds 3 --seconds 240
vita/tools/ab_session.sh --vita 192.168.1.50 --only io_cache,present_vblank_lock --rounds 5
vita/tools/ab_session.sh --dry-run          # the plan, nothing touched
```
For each pair of `vita/tools/ab_variants.txt` (`base:` lines for every run, `pair: name | A: lines | B: lines`; add your own) it writes `config.txt`, launches the game, lets `bench=play` play mission 1 for `--seconds`, waits for `clean exit` in the log (then `destroy`), pulls `log.txt`, and alternates A, B, A, B over the rounds so the run-to-run noise (about 1 fps) lands on both sides. At the end `ab_report.py` prints fps median, p5 and 1 % low per variant, the disc cache hit rate, the pace shares and, per pair, B - A with a 95 % bootstrap interval over the rounds (three or more rounds). It reads and writes only `ux0:data/infected/config.txt`, `settings.txt` (copied, restored if it changed) and `log.txt`; never `ux0:app/*/sce_sys` and never the saves. `config.txt` is put back at the end and on Ctrl-C. The results (`manifest.tsv`, `runs/N.log`, `report.txt`) stay in `ab_session_<date>/`. `vita/tools/test/test_ab_session.sh` tests all of it against a pretend console.

## Benchmarks (what to send back)

Both modes are selected in `config.txt` and need the VPK, the ISO (for `cpu`) or dumps (for `ge_replay`) in place. Run them with the
Vita on AC power, screen brightness at default, nothing else running. Send `ux0:data/infected/log.txt` afterwards.

### `bench=ge_replay` - graphics only

Replays recorded GE frames through the display list walker, the vertex decoder and the GL renderer, with no game code, so it measures the
GPU/GL path alone.

1. Record on the desktop: run the desktop build with `INFECTED_GE_DUMP=<dir>` for the scene you care about, or use the set the developer
   hands out.
2. Copy that folder (`flip_*.ge`, `pages.pack`, ...) to `ux0:data/infected/dumps/` (another folder: `bench_dump=<name>` below `ux0:data/infected/`).
3. `config.txt`:
   ```
   bench=ge_replay
   bench_flips=600
   bench_report=60
   ```
   `bench_flips=0` loops until START. `bench_report` is the window in flips.
4. Start the game. The screen shows the replayed frames. The log gets, per window and at the end:
   `[bench] ge_replay window flips=N | per flip: walk+decode X ms, GL submission Y ms, present+swap Z ms, total T ms (F fps) | submits ... gl_draws ... tex miss ... hit ... uploaded ... KiB`
   and a `totals` line (draws, merged draws, textures, shader variants and their compile time).

Send the `[bench] ge_replay window` and `totals` lines. The first window includes shader compilation; read the later ones.

### `bench=cpu` - the whole game

Runs the game normally (the threaded renderer is off for the measurement, so all categories are on one thread) and times N flips by category.

```
bench=cpu
bench_flips=3600
bench_from=0
pad_script_file=pad.script
```

`bench_from` is the first flip counted (use the flip where mission 1 starts to measure gameplay; the `[stat]` line shows the flip number),
`bench_flips` the window. At the end the log has a block of `[bench]` lines: wall time per flip in total / median / p95 / max, then
milliseconds per flip by category (guest code, GE list walk, vertex decode, GL submission, present, idle, kernel scheduler, audio, movie
decode), HLE time per library, and calls per flip. The game stops after the window. For a real player's-eye number, also send ten
seconds of `[stat]` lines from normal play with the default `threaded_renderer`.


### `bench=play` - the bot plays mission 1 (the number that matters)

```
bench=play
```

Turns the bot on (`bot=1`), keeps the **normal threaded renderer** (the framework's own `bench` modes would turn it off, so `INFECTED_BENCH` is cleared) and starts counting when the bot
is in a mission. The bot starts mission 1 from the profile on its own memory stick (`ms0_bot/`, never the player's `ms0/`; copy `bench_profile_ms0` there first). A long run finishes the mission and the game saves: put the profile back before the next comparison. Every `bench_interval` seconds (10) the log gets one line, and at the end a
`FINAL` line and a `[play] end:` line (mission COMPLETED or not, deaths, memory):

```
[play] t=  20s flips=598 fps=59.8 low1%=41.2 | guest=8.9ms ge=63% swap=3.1ms | draws/f=640 | infected=4(avg 3.1 max 4) deaths=0 | HD pack in use=2x; settings: all defaults
```

`t=` is the time since the mission began, the other numbers are for the last window (FINAL: the whole run). `fps` is the average rate of the flips of the window and `low1%` the mean rate of the slowest 1 % of
the flip intervals; `guest` the milliseconds per flip spent in game code (the flip time minus everything the port accounts for), `ge` how busy the GE thread is (over 100 % = the GPU side is the limit),
`swap` the time in the present/swap, `draws/f` GE draw submissions per flip, `infected` enemies alive now (average and maximum of the window), `settings:` every setting that differs from its default
plus the HD pack really in use. It ends at the results screen or after `bench_seconds` of play, then stops the game (`runtime stopped: bench complete (play)`).
The bot ignores the Vita's own buttons while it plays (only START + SELECT + L + R, handled by the watchdog thread, still ends the game). Dotted settings in `config.txt` (`gfx.hd_textures=4x`) decide for the run.
On the PC: `tools/bot/run.sh` and `replay_check.sh` (`tools/bot/README.md`).

Measured on the console (16 Oct 2026, defaults, HD 2x pack, 444 MHz; each run its own bot game, so about 2 fps of spread between runs):

| Build | fps | 1 % low | Notes |
| --- | --- | --- | --- |
| one renderer thread (`perf.threaded_renderer=on`) | 25 | 7 | the GE thread 97 % busy: list walk 15 ms + GL 25 ms a frame |
| Split before the threading fix | 23 | 7 | everything ran on the walker (VITAGL_NOTES.md section 4) |
| Split, threading fixed | 25 | 8 | two system calls a draw between the threads |
| Split, signals only to a sleeping thread | 30-31 | 6-7 | game 23 ms, walker ~22 ms, GL ~25 ms a frame |
| + HD textures without GPU waits, read and recoloured off the GL thread | 32 | 15 | the default now |
| the same with no draw calls (`gl_null_draw=1`) | 36 | 9 | the CPU's ceiling: vitaGL's draws are ~13 ms of the GL thread |

## What was and was not verified

See `KNOWN-ISSUES.md` and `docs/STATUS.md` (the state of every component, and what has and has not run on a console). In short: the first runs were in the Vita3K emulator with the release
candidate VPK: the logos, intro, menus and mission 1 with the default settings; the settings menu opened with the pad chord; `bench=play` (the bot plays, `[play]` lines, a clean exit),
`bench=cpu`, `bench=ge_replay`; the shader cache (70 files, nothing compiled at the start); no guest memory faults. The emulator process itself crashes after "Game closed" (an emulator
teardown bug). On a real Vita (from 10 October 2026) the game boots and plays mission 1 at a capped 30 fps (table above). **Not verified on a console:** later missions, the 4x pack, long sessions, MSAA, the touch corner, HD movies.
