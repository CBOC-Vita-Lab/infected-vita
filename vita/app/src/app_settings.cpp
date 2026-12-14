#include "app_settings.h"

#include <cstdint>

#include "app_config.h"
#include "platform.h"

#include "gpu/hd_texture_pack.hpp"
#include "kernel/kernel.hpp"
#include "overlay/overlay_host.hpp"
#include "settings/port_settings.hpp"

namespace app::settings {
namespace {

namespace port = portablekit::port;

std::uint32_t g_applied_generation = 0;
int g_applied_cpu_mhz = 0;       // the clock the settings asked for last (0 = nothing yet)
int g_applied_vsync = -1;

// The constructor greys the HD row ("No texture pack installed.") and the renderer lifts it when it first looks for the pack, which is
// after the settings list is logged and after the first menu frame: look now, so the log and the menu are right from the start.
void lift_hd_reason() {
    port::Settings& s = port::settings();
    if (s.unavailable_reason(port::Key::GfxHdTextures) != nullptr &&
        (portablekit::gpu::hd_pack_present(portablekit::gpu::hd_data_root()) || portablekit::gpu::hd_live_enabled()))
        s.set_unavailable(port::Key::GfxHdTextures, nullptr);
}

void apply() {
    port::Settings& s = port::settings();
    // perf.cpu_clock: 444 (the retail maximum) or 500. 500 MHz comes from a PSVshellPlus profile for this title (ur0:data/PSVshell/profiles/INFC00001)
    // that the game keeps in place: PSVshellPlus applies a profile when the app becomes active, so a profile written now acts from the next start.
    // The system's user-mode setter stays at 444 either way, so the MEASURED clock decides, and the menu's row shows it (port::set_measured_cpu_clock).
    // config.txt's clocks=0 keeps the application away from the clocks (and the profile) altogether.
    if (app::cfg_bool("clocks", true)) {
        const int want = (int)port::cpu_clock_mhz();
        if (want != g_applied_cpu_mhz) {
            g_applied_cpu_mhz = want;
            const bool installed = plat::psvshell_installed();
            int written = 0;
            if (installed) written = plat::psvshell_profile_set(want);
            const int measured = plat::clock_measure_mhz();
            port::set_measured_cpu_clock(measured);
            port::set_cpu_clock_reason(nullptr, nullptr);
            if (want != 444 && measured >= want - want / 20) {
                plat::logf("settings: the ARM clock runs at %d MHz (measured; PSVshellPlus profile)", measured);
            } else if (want != 444 && !installed) {
                port::set_cpu_clock_reason("needs PSVshellPlus", "500 MHz needs PSVshellPlus. Staying at 444 MHz.");
                plat::logf("settings: the ARM clock stays at %d MHz measured: 500 MHz needs PSVshellPlus, which is not installed", measured);
            } else if (want != 444 && written == 1) {
                port::set_cpu_clock_reason("500 next", "500 MHz applies on next launch (PSVshellPlus).");
                plat::logf("settings: 500 MHz from the next start (the PSVshellPlus profile was written; the clock measures %d MHz now)", measured);
            } else if (want != 444 && written == -1) {
                port::set_cpu_clock_reason("custom profile", "Custom PSVshellPlus profile found; left as-is.");
                plat::logf("settings: the ARM clock stays at %d MHz measured: the PSVshellPlus profile for this game is the player's own", measured);
            } else if (want != 444) {
                plat::logf("settings: the ARM clock stays at %d MHz measured (PSVshellPlus profile: %s)", measured, written < 0 ? "could not be written" : "in place, applied at the next start");
            } else if (written == 1) {
                plat::logf("settings: 444 MHz from the next start (the PSVshellPlus profile was changed to 444; the clock measures %d MHz now)", measured);
            } else {
                plat::logf("settings: the ARM clock is %d MHz (measured)", measured);
            }
        }
    }
    // present_vblank_lock=1 (config.txt, default 0 until the console has shown it helps): with a 30 frames a second cap every present is
    // held for two vblanks (vitaGL's swap interval 2), so the pictures cannot come at 1-3-2 vblank spacings. At 60 it changes nothing.
    int vs = vsync() ? 1 : 0;
    if (vs && app::cfg_bool("present_vblank_lock", false) && port::frame_cap() == port::FrameCap::Fps30) vs = 2;
    if (vs != g_applied_vsync) {
        g_applied_vsync = vs;
        plat::gl_set_present_interval(vs);
        plat::logf("settings: display sync %s (perf.frame_cap=%s, present_vblank_lock=%s)", vs == 2 ? "on, every second vblank" : (vs ? "on" : "off"),
                   s.value(port::Key::PerfFrameCap), app::cfg_bool("present_vblank_lock", false) ? "1" : "0");
    }
    g_applied_generation = s.generation();
}

}  // namespace

void init() {
    // The Vita's own defaults (PortableKit's apply_vita_defaults plus Infected's Direct FBO 0 MSAA 2x default):
    // split renderer across 4 cores, 60 fps cap, 500 MHz CPU clock (falls back cleanly to 444 MHz without
    // PSVshellPlus), and 2x hardware MSAA directly on Display FBO 0 (1 GXM scene, 54-59 fps).
    // A settings.txt that names a value keeps it.
    port::apply_vita_defaults(port::settings());
    port::settings().set_platform_default(port::Key::GfxAntialiasing, "msaa2");
    portablekit::overlay_host::init_settings();   // the data root comes from INFECTED_DATA_DIR (ux0:data/infected/)
    // One-time migrations for older settings.txt files (v1.0/v1.1/v2.0), consolidated behind a single
    // fast-check marker (migrations_v21.done) so warm boots pay only one stat().
    if (!plat::file_exists(plat::Root::Data, "migrations_v21.done")) {
        bool all_done = true;
        if (!plat::file_exists(plat::Root::Data, "migrations_v2.done")) {
            if (!plat::file_exists(plat::Root::Data, "cpu_clock_500.done")) {
                port::Settings& s = port::settings();
                bool ok = true;
                if (!s.overridden(port::Key::PerfCpuClock) && s.index(port::Key::PerfCpuClock) == 0u) {
                    s.set(port::Key::PerfCpuClock, "500");
                    ok = s.save();
                    plat::logf("settings: perf.cpu_clock 444 in settings.txt was the old default; it is now 500 MHz (%s)",
                               ok ? "saved" : "NOT saved");
                }
                if (ok) ok = plat::file_write_all(plat::Root::Data, "cpu_clock_500.done", "1\n", 2);
                if (!ok) all_done = false;
            }
            // 60 fps is the new default; run BEFORE AA migration so untouched 30 fps settings.txt files match defaults.
            if (!plat::file_exists(plat::Root::Data, "frame_cap_60.done")) {
                port::Settings& s = port::settings();
                bool ok = true;
                if (!s.overridden(port::Key::PerfFrameCap) && s.index(port::Key::PerfFrameCap) == 1u) {
                    s.set(port::Key::PerfFrameCap, "60");
                    ok = s.save();
                    plat::logf("settings: perf.frame_cap 30 in settings.txt was the old default; it is now 60 fps (%s)",
                               ok ? "saved" : "NOT saved");
                }
                if (ok) ok = plat::file_write_all(plat::Root::Data, "frame_cap_60.done", "1\n", 2);
                if (!ok) all_done = false;
            }
            if (!plat::file_exists(plat::Root::Data, "aa_auto.done")) {
                port::Settings& s = port::settings();
                bool ok = true;
                if (s.adopt_auto_antialiasing()) {
                    ok = s.save();
                    plat::logf("settings: gfx.antialiasing off in settings.txt was the old default; it is now Auto (%s)", ok ? "saved" : "NOT saved");
                }
                if (ok) ok = plat::file_write_all(plat::Root::Data, "aa_auto.done", "1\n", 2);
                if (!ok) all_done = false;
            }
            if (all_done) {
                plat::file_write_all(plat::Root::Data, "migrations_v2.done", "1\n", 2);
            }
        }
        // Infected v2.1: upgrade untouched v1.1/v2.0 default gfx.antialiasing=auto (index 0), or untouched
        // v1.0 default gfx.antialiasing=off (index 1 with every other setting at default and no prior aa_auto.done),
        // to msaa2 so existing installs also get single-scene Direct FBO 0 2x hardware MSAA.
        // Explicit user choices (off with custom settings, fxaa, msaa4) and config.txt overrides are preserved.
        if (!plat::file_exists(plat::Root::Data, "aa_msaa2.done")) {
            port::Settings& s = port::settings();
            bool ok = true;
            if (!s.overridden(port::Key::GfxAntialiasing)) {
                const std::uint8_t cur_aa = s.index(port::Key::GfxAntialiasing);
                bool adopt_v1_off = false;
                if (cur_aa == 1u && !plat::file_exists(plat::Root::Data, "aa_auto.done")) {
                    adopt_v1_off = true;
                    for (std::size_t i = 0; i < port::kKeyCount; ++i) {
                        const port::Key k = static_cast<port::Key>(i);
                        if (k != port::Key::GfxAntialiasing && !s.is_default(k)) {
                            adopt_v1_off = false;
                            break;
                        }
                    }
                }
                if (cur_aa == 0u || adopt_v1_off) {
                    s.set(port::Key::GfxAntialiasing, "msaa2");
                    ok = s.save();
                    plat::logf("settings: gfx.antialiasing %s in settings.txt was the old default; it is now MSAA 2x (%s)",
                               cur_aa == 0u ? "auto" : "off", ok ? "saved" : "NOT saved");
                }
            }
            if (ok) ok = plat::file_write_all(plat::Root::Data, "aa_msaa2.done", "1\n", 2);
            if (!ok) all_done = false;
        }
        if (all_done) {
            plat::file_write_all(plat::Root::Data, "migrations_v21.done", "1\n", 2);
        }
    }
    port::settings().mark_started();
}

void log_non_default() {
    lift_hd_reason();
    port::Settings& s = port::settings();
    plat::logf("settings: %s (%s)", s.path().empty() ? "(no file)" : s.path().c_str(), s.dirty() ? "changed" : "as stored");
    for (std::size_t i = 0; i < port::kKeyCount; ++i) {
        const port::Key key = static_cast<port::Key>(i);
        const char* reason = s.unavailable_reason(key);
        plat::logf("settings:   %-22s = %-9s%s%s%s%s%s", port::info(key).name, s.value(key), s.is_default(key) ? "" : "  (not the default)",
                   s.overridden(key) ? "  (config.txt override)" : "", reason ? "  [greyed: " : "", reason ? reason : "", reason ? "]" : "");
    }
}

int msaa_samples() {
    if (app::cfg_get("gl_msaa") != nullptr) return (int)app::cfg_int("gl_msaa", 0);
    return (int)port::msaa_samples();
}

bool vsync() {
    if (app::cfg_get("gl_vsync") != nullptr) return app::cfg_bool("gl_vsync", true);
    return port::frame_cap() != port::FrameCap::Off;
}

void install_appliers() {
    {
        // The list printed by init() comes before the renderer has looked for the HD packs: say what the menu will show.
        port::Settings& s = port::settings();
        lift_hd_reason();
        const char* reason = s.unavailable_reason(port::Key::GfxHdTextures);
        plat::logf("settings: gfx.hd_textures = %s%s%s%s", s.value(port::Key::GfxHdTextures), reason ? "  [greyed: " : "  [usable]",
                   reason ? reason : "", reason ? "]" : "");
    }
    apply();   // the first start: the clock the player chose
    portablekit::kernel().add_vblank_hook([] {
        if (port::settings().generation() != g_applied_generation) apply();
    });
}

void poll_touch() {
    if (plat::touch_corner_tap() && !portablekit::overlay_host::menu().is_open()) portablekit::overlay_host::menu().request_open();
}

}  // namespace app::settings
