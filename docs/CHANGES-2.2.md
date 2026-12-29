# Technical changes in 2.2

For developers. The player's summary is in [CHANGELOG.md](../CHANGELOG.md). Changes are against 2.1.1. Unless a line says so, an
item was checked by reading, host tests or compiling, not on a console. Speed figures are in [STATUS.md](STATUS.md).

## Controls and camera

- Handheld Modern: R = primary gun, L = viral gun (10 Hz pulse when **Hold to fire** is on; full-auto weapons hold Cross).
  Rear touch upper left = boost, upper right = lock-on. DS3/DS4/PSTV: R2, L2, R1, L1/L3, R3 = map.
- **Swap triggers** also swaps R and L on the handheld.
- Rear-touch Lock-On that finds no target is released after 150 ms, or at once when the right stick is used, until the finger lifts.
- Right stick Y has a dead band of 0.22 (0.35 x the X deflection when larger). Holding the stick keeps the pitch; with the stick
  released it returns to level at 18 degrees a second after 0.6 s, and only while the left stick moves the player.
- The aim curve is 0.35v + 0.65v^2, as in 2.1.1.
- Yaw-lag damping no longer depends on the frame rate.
- The right stick no longer turns a dead player.
- The quit chord (START + SELECT + L + R) does not open the settings menu.
- The one-tick movement glitch on releasing Lock-On is reduced: the release tick itself still follows the game's own code.

## Renderer and vitaGL (patches 0016 to 0020)

- Shader pack harvested again for 2.2: 221 shaders covering the 284 listed variants.
- Native 16-bit textures (5650, 5551, 4444; mipmapped 5551 goes to RGBA8), MASKFULL and GE CLEARMODE fixes, 2D feedback draws
  kept out of MSAA, a normal-length guard and a colour clamp in the shaders.
- 0016: one uniform-history table instead of one per program, a 4 MiB uniform pool, mipmap synchronisation and size guards,
  cache flush without `kubridge`, alignment fixes for read-back and 16-bit sub-images.
- 0017: a race between the garbage collector thread and the GL thread over the purge lists is closed.
- 0018: power-of-two textures repeat again (0016 had clamped them), and a failed texture allocation is reported.
- 0019: a fixed-function draw whose shader cannot be made is left out (`GL_INVALID_OPERATION`); before, the second such draw crashed.
- 0020: a triangle list that already lies in GPU memory is drawn with one call instead of three.
- The history of uniform blocks from 0016 is off by default (`gl_unihist=0`): it found 7 % of the blocks and cost a second copy of the rest.
- The GL thread was the limit in busy scenes, by the CPU cost of its draws and not by the GPU. The thread that reads the display lists now
  prepares the draws and writes their vertices into the stream buffer (`gl_prep_offload=2`, `gl_prep_stream_on_walker=1`), and joins
  neighbouring draws with the same state (`walk_merge=1`).
- A draw left out because it is invisible no longer takes the matrices of the draws after it along. Whole effects (fire, explosions, particles)
  were missing for one frame, also in 2.1: 7 of 56 recorded frames. After the fix all 56 match the one-thread renderer.
- The state derived for a draw is kept and used again for the next draw that has it (`gl_memo`), and draws are handed to the drawing thread in
  runs of eight (`ge_draw_runs`). With a usable fourth core they are prepared there (`ge_prep_stage`).
- The loading, status and error screens draw with the renderer's blit program from the shader pack. Up to 2.1.1 they used vitaGL's
  fixed-function shaders, which need `libshacccg.suprx` once: without it and without a cached copy the app crashed at the loading screen.

## AOT compiler (PortableKit patches up to 0104)

- `aot_cache_v1.bin` is made again when the compiler's sources change: its key is a hash taken at build time. Before, a new build could run
  code compiled by an older one.
- Code memory set up with `USER_MAIN_RX`, fixes in `fast_inflate` (refill and overlapping copies), a register bitmask fix and a
  guard in a VFPU peephole.

## Platform, audio and power

- `kuKernel*` and `kuPower*` calls wrapped, only in the on-Vita build.
- Suspends and resumes are recorded and handled; the start-up grace period is by time only. Long sleeps no longer wrap the clock.
- The clock is measured again after sleep before 444 MHz is requested.
- Audio pre-roll at start and after a stall, and a stall watchdog after resume.
- The stdio lock waits for a slow holder and logs its timeouts.
- Safe Mode: error screens no longer clear the marker (missing disc image and missing `kubridge` still do); runs that end during
  the first compile are counted apart and lead to Safe Mode only after three in a row.
- The display is kept awake in live gameplay, movies and loading; it may dim in menus, pause and the settings menu.
- The play-test bot finds the player through the player controller instead of scanning guest memory.

## Logs

- `[stat]`: `decode=` is audio decoding on the game's thread, `decode_bg=` what was decoded ahead on another core.
