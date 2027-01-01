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
| L / R | switch page (**Graphics**, **Performance**, **Controls**, **General**) |
| CIRCLE or START | close the menu and save |

* Each row has a one-line explanation under the list. A row in **grey** can't be used right now; the reason is shown in its place, for example that HD movies are not installed.
* Your choices are saved in `ux0:data/infected/settings.txt`. **Delete that file to go back to the defaults.**
* **Coming from an older version:** your choices are kept. An anti-aliasing setting you never changed becomes **MSAA 2x**, today's default.
* A value marked **restart needed** takes effect the next time you start the game.

> **SELECT + START opens the menu. It does not quit.** To leave the game, hold **START + SELECT + L + R** for about a second. That
> ends the game cleanly and saves the end of `log.txt`. Closing it from the home screen also works, but the last lines of the log can be lost.

## Recommended settings

The defaults are the recommended settings: 960x544, **MSAA 2x**, HD textures **Automatic**, **60 fps** frame limit, frame skip
**Auto**, the **Split** renderer and **500 MHz** (444 MHz without PSVshellPlus). They aim for 60 frames a second; measured on
2.2 in combat: about 57 in mission 1 and 53 to 56 in mission 2. Older measurements, labelled with their version, are in [docs/STATUS.md](docs/STATUS.md).

The heavier optional visuals are **Pixel lighting**, **MSAA 4x**, **Sharpen** and **Deband** (a full-screen pass) and
**Effects resolution: Double**. Turn **Show FPS** on to compare.

**Cost** in the tables below means how much slower an option makes the game: None, Low, Medium or High. A cost that was **measured** says so. The rest are estimates.

## Graphics page

![The graphics page of the settings menu](docs/img/settings-graphics.png)

| Option | Values (Vita default in bold) | What it does | Cost |
| --- | --- | --- | --- |
| **HD textures** | **Automatic**, Off, 2x, 4x pack | Sharper textures from `texpack_2x.bin` or `texpack_4x.bin` in `ux0:data/infected/` (made from your own disc, see [HD-TEXTURES.md](HD-TEXTURES.md)). **Automatic** uses the 2x pack if it is there, else the 4x pack; what no pack holds is made on the Vita while you play and kept in `texcache_2x.bin` (256 MB at most). | 2x: Low. 4x: Medium |
| **Texture filter** | **Smooth**, Original | Smooth: the 3D world is filtered smoothly instead of in blocky pixels. The HUD, menus and text stay exactly as the game draws them. Original: what the PSP shows. | Low |
| **Mipmaps** | **On**, Off | Smaller copies of each texture for faraway ground and walls, so they don't shimmer. Uses about a third more texture memory. | Low |
| **Mip blending** | **Off**, On | Optional trilinear filtering (`GL_LINEAR_MIPMAP_LINEAR`) between mip levels on HD textures. | Low |
| **Anti-aliasing** | Auto, Off, FXAA, **MSAA 2x**, MSAA 4x | Smooths jagged edges. **MSAA 2x** uses the Vita's hardware multisampling. **Auto** uses 2x MSAA or FXAA while there is room for it. **FXAA** filters every frame. A change to **MSAA** needs a restart. | MSAA 2x: Medium. Auto/FXAA: Low–Medium. MSAA 4x: High |
| **Sharpen** | **0** (Off), 1–10 | Post-process contrast-adaptive sharpening pass (`0` = off, `1`–`10` = subtle to strong). | Medium (adds a full-screen resolve pass) |
| **Deband** | **0** (Off), 1–10 | Interleaved gradient-noise dithering inside the post pass to smooth color banding in dark skies and fire glows. | Low (piggybacks on post pass) |
| **Pixel lighting** | **Off**, On | Lights characters per pixel instead of per vertex. | High |
| **Effects resolution** | **Normal**, Double | The resolution of the hidden pictures behind the glow and blur effects. Double makes glows finer. | Medium |
| **Movie scaling** | Edge-adaptive, **Sharp**, Bilinear | How the 480x272 movies are enlarged to the screen. | Low |
| **Image scaling** | Edge-adaptive, **Smooth** | How large 2D pictures (menus, loading screens) are enlarged. | Low |
| **HD movies** | **Off**, On | **Experimental.** Plays 960×544 versions of the 18 movies if you have made them (`tools/hdmovies`). Grey when they are not installed. | Low |

## Performance page

![The performance page of the settings menu](docs/img/settings-performance.png)

| Option | Values (Vita default in bold) | What it does | Cost |
| --- | --- | --- | --- |
| **Frame limit** | **60 fps**, 30 fps, Off | The most frames shown per second. **30 fps** saves power. **Off** disables display sync (may tear). | None |
| **Frame skip** | **Auto**, Off | When the drawing can't keep up, the game leaves a picture undrawn and carries on at its own speed. The action and the sound stay steady and only the picture gets choppier. It does nothing while the drawing keeps up. Off: the game waits for every picture and slows down instead. Only with the **Split** renderer. | None |
| **Show FPS** | **Off**, On | A counter in the top-left corner: pictures per second, milliseconds per picture and the number of draws. | Low |
| **Resolution** | **960x544**, 720x408 | The size the 3D picture and the HUD are drawn at. 720x408 draws 56 % of the pixels and is enlarged to the screen: a softer picture, less work for the graphics chip. **Restart needed.** | 960x544: Low |
| **Renderer thread** | **Split**, On, Off | **Split** (the Vita's default and the fastest): the game runs on Core 0, GE command walking on Core 2, and GL submission on Core 1, with audio/media/I/O on Core 3. **Restart needed.** | None |
| **CPU clock** | 444 MHz, **500 MHz** | The Vita's processor speed. 500 MHz needs PSVshellPlus and takes effect from the next start after the game writes its profile; without it the game runs at 444 MHz. Higher runs hotter. | None (faster) |
| **Enemy density** | **100%**, 125%, 150%, 200% | How many enemies can be alive at once in an area: 8 in mission 1 at 100%, up to 16 at 200%. **Applies at the next mission** (or retry). | 125%: Low. 200%: Medium |
| **View distance** | **100%**, 150%, 200% | How far the world is drawn before fog hides it. Changes at once. | 150%–200%: Low–Medium |

## Controls page

![The controls page of the settings menu](docs/img/settings-controls.png)

| Option | Values (default in bold) | What it does |
| --- | --- | --- |
| **Button layout** | **Modern**, Classic | **Modern** is a twin-stick layout in live gameplay (game menus keep the PSP buttons): left stick moves, right stick aims, **R** (pad: **R2**) primary gun, **L** (**L2**) viral gun, rear touch upper right (**R1**) lock on, upper left (**L1**/**L3**) speed boost, tap **SELECT** (**R3**) for the map. **Classic** is the PSP layout unchanged. |
| **Hold to fire** | **On**, Off | With the Modern layout, holding the Primary or Viral gun trigger keeps shooting continuously instead of requiring a tap per shot. |
| **Aim sensitivity** | 1–10 (default **4**) | How fast the right stick turns and tilts the camera (Modern layout). |
| **Invert camera Y** | **Off**, On | Flips the vertical (pitch) direction of the right stick in Modern twin-stick gameplay. |
| **Stick deadzone** | 5%, **10%**, 15%, 20% | Circular radial deadzone with smooth rescaling applied to both sticks in all modes, eliminating stick drift without square-axis snapping. |
| **Rear touch actions** | **On**, Off | Handheld, Modern layout: the upper right of the rear pad locks on and strafes, the upper left boosts. The outer and lower edges are ignored. With **Off**, **Circle** still boosts, but there is no lock-on button (use **Classic** for that). |
| **Swap triggers** | **Off**, On | Works on both handheld PS Vita and PSTV / paired DS3/DS4 controllers in Modern gameplay: on handheld, swaps **R** and **L** between Primary Gun and Viral Gun; on DS3/DS4, swaps **L1/R1** and **L2/R2** so the bumpers fire the Primary and Viral guns while the triggers lock on and boost. |

## General page

| Option | Values (default in bold) | What it does |
| --- | --- | --- |
| **Intro movies** | **Play**, Skip | **Skip** ends the logo and intro movies from the next start. Story movies are never skipped. |

See [CONTROLS.md](CONTROLS.md) for the full handheld and PSTV/DS3/DS4 button tables. None of the controls options cost any speed.

## Screen dimming

The screen stays on while you play a mission, while a movie runs and while the game loads. In the game's menus, in pause and in the
settings menu the Vita may dim it as usual.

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
