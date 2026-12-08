// app_ui.h - the start-up screen, the status HUD and the fatal-error screen: text on top of the finished frame, drawn
// into an RGBA buffer on the CPU and shown by a textured quad (or by vitaGL's display callback with overlay=cpu), so none of it needs a
// renderer or a shader.
#pragma once

#include <stdarg.h>
#include <stdint.h>

#include <vector>

namespace app::ui {

// Installs the overlay. Call right after plat::gl_init succeeded (or instead of GL on a headless build: everything is then log-only).
// overlay=gpu (config.txt, the default): drawn by the GPU as a textured quad at every swap (plat::gl_set_overlay_composite; the default, and the only one
// Vita3K shows); overlay=cpu: CPU-drawn into the display buffer by vitaGL's display callback.
void init();

// The boot screen: a title, a scrolling list of lines (also written to the log) and one progress bar.
void boot_title(const char* title);
void boot_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void boot_progress(float fraction, const char* label);   // fraction < 0 hides the bar
void boot_hide();                                         // the boot text goes away (the game's frames are on screen)

// The picture behind the boot screen and the error screen (app_boot_art.h): w x h pixels, red in the low byte. `text_top` is the first row
// free for text (below the logo). The boot screen then draws its lines on a darkened panel. boot_hide() frees the picture.
void set_art(std::vector<uint32_t>&& pixels, int w, int h, int text_top);

// The status HUD (hud=1 in config.txt): two lines at the top left, text from the status line.
void hud_set(const char* line1, const char* line2);
void hud_enable(bool on);

// A full-screen message in red (fatal errors): title, wrapped body and a footer such as "Press START to exit".
void message_show(const char* title, const char* body, const char* footer);
void message_hide();

// The loading screen (PortableKit host/loading, config.txt ui_loading_bar, default 1): a loading BAR over the game's own art from the disc,
// shown from the start of the program until the game's FIRST present, from whatever path it comes (the overlay sees every swap that did not
// come from present() below). The start-up code names the phase it is in and how much of the whole bar the phase owns; the screen does the
// rest (spinner, percentage, remaining time, fade). It ends once and for good: nothing brings it back over the game. With ui_loading_bar=0
// the old text boot screen is used.
void loading_begin();   // fades in (once; never after the game's first picture)
// A phase: the caption, the share of the whole bar it owns (from..to), eta (show the remaining time), creep_tau_s > 0 for a phase without a
// progress of its own (the bar creeps so it never sits still), a footer line.
void loading_phase(const char* caption, float from, float to, bool eta = false, float creep_tau_s = 0.0f, const char* footer = nullptr);
void loading_progress(float local, const char* detail = nullptr);   // 0..1 inside the phase; draws at most every 150 ms
void loading_pump();                                                // draws if 150 ms passed (long loops with no progress of their own)
bool loading_active();                                              // the screen is up (or fading out)

// Draws one frame of the current screen from the GL thread (clear + swap). Used while nothing else presents frames.
void present();

}  // namespace app::ui
