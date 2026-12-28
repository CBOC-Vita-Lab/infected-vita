# The settings menu and the performance options

The port has its own settings menu on top of the game. It covers the picture, speed, controls and some gameplay options. This page describes:

* how to open the menu;
* what each row does and what it costs;
* the speed features that are always on;
* the extra switches for testers.

## Opening the menu

* **Hold SELECT + START** for half a second, **or**
* **tap the top-right corner** of the front touch screen.

It works anywhere, in a mission or in the game's own menus. The game **pauses** while the menu is open: its clock stops and so does the sound. Close the menu and the game carries on from the same moment.

| Button | In the menu |
| --- | --- |
| UP / DOWN | choose a row |
| LEFT / RIGHT | change the value |
| L / R | switch page (**Graphics**, **Performance**, **Controls**) |
| CIRCLE or START | close the menu and save |

* Each row has a one-line explanation under the list. A row in **grey** can't be used right now; the reason is shown in its place, for example "No texture pack installed".
* Your choices are saved in `ux0:data/infected/settings.txt`. **Delete that file to go back to the defaults.**
* **Coming from version 1.0:** anti-aliasing is **Auto** now. If you never changed anything in the menu, you get Auto by itself at the first start. If you did change
  something, your anti-aliasing stays as it was (the old menu saved every row, so the port can't tell a chosen Off from an untouched one): pick **Auto** in the menu if you want it.
* A value marked **restart needed** takes effect the next time you start the game.

> **SELECT + START opens the menu. It does not quit.** To leave the game, hold **START + SELECT + L + R** for about a second. That
> ends the game cleanly and saves the end of `log.txt`. Closing it from the home screen also works, but the last lines of the log can be lost.

## Recommended settings

**The v2.1 defaults target up to 60 fps at full native `960×544` with `2× Hardware MSAA` and HD `2×` textures.** HD textures (**Automatic**: the 2× pack when installed), smooth texture filter, mipmaps, **MSAA 2x**, effects Normal, **60 fps** frame limit, frame skip Auto, the Split renderer, and **500 MHz** CPU clock (automatically falling back to `444 MHz` when PSVshellPlus is not installed) are enabled out of the box.

These were measured on a retail PS Vita (`960×544`, HD `2×` pack, 264 precompiled shaders in `shaders.vgxpack`):

| Settings | Frames shown per second |
| --- | --- |
| **v2.1 Defaults — Mission 1 (`100%`, `500 MHz` + Core 3, `2× HW MSAA`, On-Vita AOT + PGO)** | **53.9 fps avg** (peaking **59.2 fps**, `0` shader compiles) |
| **v2.1 Heavy Horde (`200%/200%`, `500 MHz` + Core 3, `2× HW MSAA`, 16 infected)** | **50.2 fps avg** (peaking **59.1 fps**, full mission completed) |
| **v2.1 Visual Stress (`2× MSAA` + `pixel_lighting=on` + `sharpen=2` + `deband=2` + `200%` Horde)** | **44.4 fps avg** (peaking **50.7 fps**, `0` shader compiles) |
| **v2.1 Stock Vita (`444 MHz`, `core3=0` without 4th core or OC, `2× HW MSAA`)** | **49.0 fps** Heavy Horde `200%` / **54.3 fps** Mission 1 (`100%`) |
| **v2.0 PC-Built (`500 MHz` + Core 3, `2× HW MSAA`, GCC 15 PGO+LTO)** | **58.8 fps** Mission 1 / **58.5 fps** Heavy Horde `200%` |
| *v1.0–v1.1 Historical Reference (30 cap, AA Off / FXAA)* | 30 fps (AA Off / light FXAA); 10–14 fps with v1.0 pixel lighting + 4× pack |

The heavier optional visuals are **Pixel lighting**, **MSAA 4x**, **Sharpen / Deband** (which add a full-screen post pass), and **Effects resolution: Double**. In v2.1, pixel lighting is 2.5–3× faster via FP16 early-discard shaders and ships precompiled in `shaders.vgxpack` (`0` compile stalls). Turn **Show FPS** on to compare any option live.

**Cost** in the tables below means how much slower an option makes the game: None, Low, Medium or High. A cost that was **measured** says so. The rest are estimates.

## Graphics page

![The graphics page of the settings menu](docs/img/settings-graphics.png)

| Option | Values (Vita default in bold) | What it does | Cost |
| --- | --- | --- | --- |
| **HD textures** | **Automatic**, Off, 2x pack, 4x pack | Replaces the game's textures with sharper ones from `texpack_2x.bin` or `texpack_4x.bin` in `ux0:data/infected/` (made from your own disc, see [`docs/BUILDING.md`](docs/BUILDING.md)). **Automatic** uses the 2x pack if it is there, else the 4x pack. Changes in a few seconds, no restart. Grey when no pack is installed. | 2x: Low (holds 50–59 fps). 4x: Medium |
| **Texture filter** | **Smooth**, Original | Smooth: the 3D world is filtered smoothly instead of in blocky pixels. The HUD, menus and text stay exactly as the game draws them. Original: what the PSP shows. | Low |
| **Mipmaps** | **On**, Off | Smaller copies of each texture for faraway ground and walls, so they don't shimmer. Uses about a third more texture memory. | Low |
| **Mip blend** | **Off**, On | Optional trilinear filtering (`GL_LINEAR_MIPMAP_LINEAR`) between mip levels on HD textures. | Low |
| **Anti-aliasing** | Auto, Off, FXAA, **MSAA 2x**, MSAA 4x | Smooths jagged edges. **MSAA 2x** (the default) uses the Vita's hardware multisampling directly on the main display target (`direct_fbo0`) for crisp geometry edges with minimal overhead. **Auto** uses FXAA when GPU time allows and scales 3D to 85% under heavy load. **FXAA** applies post-process AA on every frame. **MSAA** changes require a **restart**. | MSAA 2x: Low (50–59 fps measured). Auto/FXAA: Medium. MSAA 4x: High |
| **Sharpen** | **0** (Off), 1–10 | Post-process contrast-adaptive sharpening pass (`0` = off, `1`–`10` = subtle to strong). | Medium (adds a full-screen resolve pass) |
| **Deband** | **0** (Off), 1–10 | Interleaved gradient-noise dithering inside the post pass to smooth color banding in dark skies and fire glows. | Low (piggybacks on post pass) |
| **Pixel lighting** | **Off**, On | Lights characters per pixel instead of per vertex for smoother highlights. Precompiled in v2.1's `shaders.vgxpack` (`0` stalls) and 2.5–3× faster via FP16 early-discard. | Medium–High (44.4 fps measured even combined with `sharpen=2`, `deband=2`, `2× MSAA`, and `200%` Horde) |
| **Effects resolution** | **Normal**, Double | The resolution of the hidden pictures behind the glow and blur effects. Double makes glows finer. | Medium |
| **Movie scaling** | **Sharp**, Edge, Bilinear | How the original 480×272 movies are enlarged to the screen. Sharp uses bicubic scaling; Edge uses edge-adaptive scaling; Bilinear is softer. | Low |
| **Image scaling** | **Smooth**, Sharp, Edge | How large 2D still pictures (menus, loading plates) are enlarged to `960×544`. | Low |
| **HD movies** | **Off**, On | **Experimental.** Plays 960×544 versions of the 18 movies if you have made them (`tools/hdmovies`). Grey when they are not installed. | Low |

## Performance page

![The performance page of the settings menu](docs/img/settings-performance.png)

| Option | Values (Vita default in bold) | What it does | Cost |
| --- | --- | --- | --- |
| **Frame limit** | **60 fps**, 30 fps, Off | The most pictures shown per second. **60 fps** is the default in v2.0+/v2.1. **30 fps** locks to a steady 30 for cooler/longer battery play. **Off** disables vsync (may tear). | None |
| **Frame skip** | **Auto**, Off | When the drawing can't keep up, the game leaves a picture undrawn and carries on at its own speed. The action and the sound stay steady and only the picture gets choppier. It does nothing while the drawing keeps up. Off: the game waits for every picture and slows down instead. Only with the **Split** renderer. | None |
| **Show FPS** | **Off**, On | A counter in the top-left corner: pictures per second, milliseconds per picture and the number of draws. | Low |
| **Resolution** | **960x544**, 720x408 | The size the 3D picture and the HUD are drawn at. 720x408 draws 56 % of the pixels and is enlarged to the screen: a softer picture, less work for the graphics chip. **Restart needed.** | 960x544: Low |
| **Renderer thread** | **Split**, On, Off | **Split** (the Vita's default and the fastest): the game runs on Core 0, GE command walking on Core 2, and GL submission on Core 1, with audio/media/I/O on Core 3. **Restart needed.** | None |
| **CPU clock** | 444 MHz, **500 MHz** | The Vita's processor speed. `444 MHz` is the retail maximum (verified crash-free at `49–54 fps` even without Core 3); `500 MHz` gives every core ~12% more headroom via PSVshellPlus (`INSTALL.md`). A deferred 1 s boot clock check avoids racing PSVshellPlus profiles. | None (faster) |
| **Enemy density** | **100%**, 125%, 150%, 200% | How many enemies can be alive at once in an area: 8 in mission 1 at 100%, up to 16 at 200%. **Applies at the next mission** (or retry). | 125%: Low. 200%: Medium (50.2 fps avg measured on AOT) |
| **View distance** | **100%**, 150%, 200% | How far the world is drawn before fog hides it. Changes at once. | 150%–200%: Low–Medium |
| **Intro movies** *(General page)* | **Play**, Skip | Skips startup logo/intro movies to boot straight to the title screen (`general.intro_movies=skip`). | None (faster startup) |

## Controls page

![The controls page of the settings menu](docs/img/settings-controls.png)

| Option | Values (default in bold) | What it does |
| --- | --- | --- |
| **Button layout** | **Modern**, Classic | **Modern** turns live gameplay into a twin-stick shooter (while game menus keep the standard PSP buttons): the **left stick** moves and strafes in 360°, the **right stick** aims the camera, **R** (or **R2** on PSTV/DS3/DS4) fires the Primary Gun (**Cross**), **L** (or **L2**) fires the Viral Gun (**Square**), **Rear touch Right** (or **R1**) locks on and strafes, **Rear touch Left** (or **L1/L3**) activates Speed Boost, and tapping **SELECT** (or **R3**) opens the map. **Classic** is the PSP layout unchanged. |
| **Hold to fire** | **On**, Off | With the Modern layout, holding the Primary or Viral gun trigger keeps shooting continuously instead of requiring a tap per shot. |
| **Aim sensitivity** | 1–10 (default **4**) | How quickly the right stick turns and pitches the camera in Modern twin-stick gameplay (`95–405 deg/s`). |
| **Invert Y** | **Off**, On | Flips the vertical (pitch) direction of the right stick in Modern twin-stick gameplay. |
| **Stick deadzone** | 5%, **10%**, 15%, 20% | Circular radial deadzone with smooth rescaling applied to both sticks in all modes, eliminating stick drift without square-axis snapping. |
| **Rear touch** | **On**, Off | On a handheld PS Vita in Modern gameplay, touching the upper-right rear touchpad locks on and strafes (**PSP R**) and the upper-left activates speed boost (**Circle**). Outer and lower edges are ignored to avoid accidental palm touches. If turned **Off**, Speed Boost remains on **Circle** and free-aim replaces Lock-On. |
| **Swap triggers** | **Off**, On | Works on both handheld PS Vita and PSTV / paired DS3/DS4 controllers in Modern gameplay: on handheld, swaps **R** and **L** between Primary Gun and Viral Gun; on DS3/DS4, swaps **L1/R1** and **L2/R2** so the bumpers fire the Primary and Viral guns while the triggers lock on and boost. |

See [CONTROLS.md](CONTROLS.md) for the full handheld and PSTV/DS3/DS4 button tables. None of the controls options cost any speed.

## Speed features that are always on

These need no setting. Each has a switch in `config.txt` (below) to turn it off for testing.

| Feature | What it does |
| --- | --- |
| **Three cores, four when the system allows** | The game, the reading of its drawing commands, and the drawing run on three separate cores. The game also unlocks the Vita's **fourth core** for itself with a small module inside the package (`module/infected_core3.skprx`, firmware 3.60-3.74, unloaded when the game quits). Nothing to install. Audio, the movie decoder and the music decoder then run on core 3. |
| **Music decoded ahead** | The game's ATRAC3plus music and voices are decoded one frame early on the helper core, so the game's own core doesn't spend about 3 ms of every frame on it. |
| **Shaders prepared at start** | The package lists the shader programs the game uses. They are prepared during the logos, so a mission doesn't pause the first time an effect appears. The FXAA shader (for Auto and FXAA) is prepared there too; pixel lighting's are added to the list the first time they are used. |
| **Invisible draws skipped** | Sprites and effects the game has faded to fully transparent are not sent to the graphics chip. |
| **Alpha tests dropped when they can't fail** | A draw whose pixels can never be rejected by the game's alpha test is drawn without the test: a shorter, faster program, the same picture. It now covers 71% of the alpha-tested area in mission 1 (46% before). |
| **Compressed HD recolours** | HD textures the game recolours are kept compressed: 8 times less memory for them, 2.4 times less HD texture memory overall in a mission-1 sample (7.8 to 3.3 MB). |
| **Frame skip, 60 fps frame limit, Split renderer, 500 MHz** | The defaults of the Performance page above: targets up to 60 fps, skips late frames cleanly so gameplay and audio stay on pace, and uses 500 MHz when PSVshellPlus is installed (falling back safely to 444 MHz otherwise). |
| **Direct FBO 0 `2× Hardware MSAA`** | Smooths edges natively on the SGX543 without a full-screen resolve pass (see the Graphics page). |
| **Compact vertices, fewer state changes** | 3D models are sent to the graphics chip without the vertex data their shader doesn't read. The graphics library is not asked to set again the state the previous draw already set. |

## Settings for testers (`config.txt`)

A text file `ux0:data/infected/config.txt` with `name=value` lines changes things for the whole run. The file is optional; normal play doesn't need it. Lines that matter for speed tests:

| Line | What it does |
| --- | --- |
| `gfx.anything=value`, `perf.anything=value`, `controls.anything=value` | Fixes a menu setting for the run (for example `gfx.antialiasing=off`, which also stops Auto). The menu shows that value and can't change it, and it isn't saved. |
| `clocks=0` | The game doesn't touch the clocks, and doesn't write the PSVshellPlus profile. |
| `core3_unlock=0` / `core3=0` | Doesn't load the fourth-core module (core 3 is then used only if another plugin already allows it) / never uses core 3. |
| `atrac_ahead=0` | Decodes the music on the game's own core (for comparisons). |
| `gl_skip_invisible=0` | Draws the fully transparent sprites anyway. |
| `gl_compact_vertices=0`, `gl_vgl_skip_redundant=0`, `gl_rt_scenes=0`, `gl_alpha_elide=0`, `gl_alpha_elide_range=0` | Turn off the other drawing speed-ups, to compare. `log.txt` lists them in its `[gl] speed features:` line. |
| `gl_blend_elide=0`, `gl_target_precreate=0`, `gl_scene_depth_trim=0`, `gl_vgl_gc_pause_ms=0` | Turn off the newest speed-ups (blending off where it cannot change the picture, every effect target made at start, shorter wait after a GPU memory failure, shorter depth loads), to compare. `gl_alpha_census` and `gl_warm_check` only count and log. `gl_scene_mask_skip=1` is an experiment. |
| `gl_aa_auto=0` / `gl_aa_auto=2` | Anti-aliasing Auto behaves as Off (the way it was before Auto existed) / as FXAA always. `gfx.antialiasing=off` fixes the menu row to Off. |
| `gl_scene_scale=0` / `gl_scene_scale=2` / `hd_recolour_dxt=0` | no temporary 85% scene size as Auto's last step / the 85% size always (to compare) / recoloured HD textures stay RGBA8 (more memory). |
| `io_cache=0` / `ui_boot_art=0` / `present_vblank_lock=1` | Reads the disc as before, without the cache and read-ahead / the start-up screen without the game's own pictures (text only) / holds every picture for two display refreshes at the 30 cap (experimental). |
| `gl_fxaa_quality=high` | The first, dearer version of the FXAA filter. |
| `log_sync=1` | Saves every log line as it is written. Slower; use it when the game crashes, so the last lines are kept. |

`vita/README-VITA.md` has the full list (benchmarks, the play-testing bot, diagnostics) and explains the log lines. [`vita/release/config.txt.example`](vita/release/config.txt.example)
is a ready file with every line switched off.

## How the texture options work together

* A texture from an HD pack keeps the smaller copies stored in the pack. Turning **Mipmaps** off uses only its full-size picture.
* **Texture filter = Original** with an HD pack: HD textures are still shrunk smoothly (blocky shrinking would shimmer badly at four times the size). When they are enlarged, the game's own choice decides.
* If the game is slow, turn off, in this order: **Pixel lighting**, **MSAA 4x / FXAA always on** (Auto already gets out of the way by itself), **Effects resolution: Double**, then the **4x pack** (use 2x).

## The HD texture packs

| File in `ux0:data/infected/` | Size | What it is |
| --- | --- | --- |
| `texpack_2x.bin` | 72.2 MB | 2,625 textures at twice the size. **Automatic** uses this one. |
| `texpack_4x.bin` | 102.4 MB | The *mixed* pack (the texture builder calls it `texpack_4x_mixed.bin`; save it as `texpack_4x.bin`): world, props and effects at four times the size, characters and menus at twice. |

The full 4x pack (274 MB) is for PCs and doesn't fit the Vita's texture memory; the game warns in `log.txt` if it finds one.

**Texture memory.** The packs may use 32 MB (2x) or 48 MB (4x) of graphics memory. Textures that don't fit stay as they were; nothing breaks.
Textures of a mission you have left are freed after about ten seconds.

**If the game crashes, stutters or shows white textures:** set HD textures to Off first, then MSAA, then Pixel lighting, then anti-aliasing to Off.
