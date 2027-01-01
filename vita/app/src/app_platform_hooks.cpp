#include "app_platform_hooks.h"

#include "platform.h"
#include "app_config.h"
#include "app_hd_movie.h"
#include "app_movie_hwdec.h"
#include "app_settings.h"
#include "infected_controls.hpp"
#include "pad_layout.h"

#include "audio/audio_sink.hpp"
#include "gpu/ge_worker.hpp"
#include "gpu/gl/gl_hd_textures.hpp"
#include "gpu/hd_texture_pack.hpp"
#include "input/pad_provider.hpp"
#include "kernel/iso_image.hpp"
#include "kernel/iso_read_cache.hpp"
#include "kernel/kernel.hpp"
#include "kernel/kernel_platform.hpp"
#include "movie/avc_decoder.hpp"
#include "movie/mp4_reader.hpp"
#include "overlay/overlay_host.hpp"
#include "settings/port_settings.hpp"

#include <cstring>

namespace app {
namespace {

plat::Event* g_kernel_event = nullptr;

uint64_t kp_monotonic_us() { return plat::now_us(); }
void kp_wait(uint64_t timeout_us) {
    // Event semantics of KernelPlatform: a signal that arrived before the wait is not lost; auto-reset event.
    if (timeout_us == 0) return;
    plat::event_wait(g_kernel_event, (int64_t)timeout_us);
}
void kp_sleep_us(uint64_t timeout_us) {
    if (timeout_us == 0) return;
    plat::sleep_us(timeout_us > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)timeout_us);
}
void kp_signal() { plat::event_signal(g_kernel_event); }

// The GE thread's seam (gpu::GeWorkerPlatform): events and threads of the platform layer.
void* gw_event_create() { return plat::event_create(/*auto_reset=*/true, /*initially_signalled=*/false); }
void gw_event_destroy(void* e) { plat::event_destroy(static_cast<plat::Event*>(e)); }
void gw_event_wait(void* e, uint64_t timeout_us) {
    if (timeout_us == 0) return;
    plat::event_wait(static_cast<plat::Event*>(e), (int64_t)timeout_us);
}
void gw_event_signal(void* e) { plat::event_signal(static_cast<plat::Event*>(e)); }
void* gw_thread_start(void (*fn)(void*), void* arg, const char* name, int core, size_t stack_bytes) {
    plat::ThreadDesc d;
    d.name = name;
    d.fn = fn;
    d.arg = arg;
    d.stack_bytes = stack_bytes;
    d.core = core;
    if (name && (std::strcmp(name, "ge-walker") == 0 || std::strcmp(name, "ge-prep") == 0)) {
        d.priority = -12;   // ge-prep works in bursts of some 25 us between short sleeps: ahead of the sound decoder it shares core 3 with, never for long
    }
    return plat::thread_start(d);
}
void gw_thread_join(void* t) { plat::thread_join(static_cast<plat::Thread*>(t)); }
// The disc read-ahead worker (kernel/iso_read_cache.hpp): on the helper core (core 3 when the application may use it, else core 2) and
// less urgent than the walker that may share core 2.
void* io_thread_start(void (*fn)(void*), void* arg, const char* name, int core, int priority, size_t stack_bytes) {
    plat::ThreadDesc d;
    d.name = name;
    d.fn = fn;
    d.arg = arg;
    d.stack_bytes = stack_bytes;
    d.core = core;
    d.priority = priority;
    return plat::thread_start(d);
}
// The texture loader's pause between the rows and blocks of a texture it builds (see HdThreadPlatform::sleep_us).
void hd_sleep_us(uint32_t us) { plat::sleep_us(us); }
void gw_pin_current(int core) { (void)plat::thread_set_core(nullptr, core); }

// The way out of the game: START+SELECT+L+R (or L2+R2 on PSTV) held for 0.7 s. SCE_CTRL_PSBUTTON shares its bit
// (0x00010000) with SCE_CTRL_INTERCEPTED on Vita, so it must never trigger a quit. The pad read of the guest (executor
// thread) turns it into a normal stop of the scheduler; the watchdog thread (app_status.cpp) is the way out when
// the guest does not read the pad any more.
constexpr uint32_t kQuitFace = plat::PAD_START | plat::PAD_SELECT;
constexpr uint32_t kQuitShoulders = plat::PAD_LTRIGGER | plat::PAD_RTRIGGER;
constexpr uint32_t kQuitTriggers = plat::PAD_L2 | plat::PAD_R2;
uint64_t g_combo_since_us = 0;

// The controls layout (settings controls.layout; the mapping itself is in pad_layout.h).
padlayout::State g_layout;

bool pad_read(portablekit::PadSample& out) {
    namespace port = portablekit::port;
    plat::PadState s;
    if (!plat::pad_poll(&s)) return false;
    app::settings::poll_touch();   // the top-right corner of the touch screen opens the settings menu
    const uint64_t now = s.time_us ? s.time_us : plat::now_us();

    const bool quit_lr = ((s.buttons & kQuitShoulders) == kQuitShoulders) ||
                         (s.has_ext_triggers && (s.buttons & kQuitTriggers) == kQuitTriggers);
    const bool quit_combo = ((s.buttons & kQuitFace) == kQuitFace) && quit_lr;
    if (quit_combo) {
        if (g_combo_since_us == 0) g_combo_since_us = now;
        if (now - g_combo_since_us >= 700000ull) {
            portablekit::Kernel& k = portablekit::kernel();
            if (!k.runtime().stopped()) {
                plat::logf("quit requested from the pad (START+SELECT+L+R)");
                k.runtime().stop("quit: requested from the pad");
            }
        }
    } else {
        g_combo_since_us = 0;
    }

    const uint8_t dz_pct = port::stick_deadzone_percent();
    const padlayout::StickVec left = padlayout::radial_deadzone(s.lx, s.ly, dz_pct);
    const padlayout::StickVec right = padlayout::radial_deadzone(s.rx, s.ry, dz_pct);
    const uint8_t packed_rx = padlayout::pack_stick_u8(right.x);
    const uint8_t packed_ry = padlayout::pack_stick_u8(right.y);

    // The settings menu has its own buttons (L and R turn its pages, Left/Right changes a value): it reads the pad through this
    // reader, so while it is open (or outside live gameplay) the Vita's buttons pass through unchanged.
    const bool modern = port::control_layout() == port::ControlLayout::Modern;
    const bool menu_open = portablekit::overlay_host::menu().is_open();
    const bool in_gameplay = infected::controls::is_live_gameplay();
    const bool hooks = infected::controls::hooks_installed();

    padlayout::Input pin;
    pin.buttons = s.buttons;
    pin.right_y = packed_ry;
    pin.has_ext_triggers = s.has_ext_triggers;
    pin.rear_left = s.rear_left;
    pin.rear_right = s.rear_right;
    pin.lock_no_target = infected::controls::is_lock_without_target();
    pin.right_stick_moved = right.x * right.x + right.y * right.y > 0.2f * 0.2f;

    padlayout::Options popt;
    popt.modern = modern;
    popt.in_gameplay = in_gameplay && !menu_open && (!hooks || infected::controls::hook_tick_fresh());
    popt.auto_fire = port::auto_fire();
    // Hold solid kCross ONLY when the active weapon is confirmed full-auto (MP5, Chainsaw); semi-auto weapons
    // (Pistol, Shotgun) prime on press (f_088A0904) and fire on release (f_088A0BDC), so they pulse cleanly.
    popt.native_auto_fire = hooks && popt.modern && popt.in_gameplay && popt.auto_fire &&
                            infected::controls::hook_tick_fresh() &&
                            infected::controls::is_active_weapon_full_auto();
    popt.twin_stick_hooks = hooks;
    popt.rear_touch = port::rear_touch();
    popt.swap_triggers = port::swap_triggers();

    out.buttons = padlayout::apply(g_layout, pin, popt, now);

    infected::controls::set_live_input(
        menu_open ? 0.0f : left.x,
        menu_open ? 0.0f : left.y,
        menu_open ? 0.0f : right.x,
        menu_open ? 0.0f : right.y);

    // In unlocked Modern twin-stick gameplay, zero the PSP analog stick so CPSPStndController does not tank-turn
    // Officer Stevens from Left Stick X while the engine hook drives true 360-degree strafe + movement.
    if (modern && !menu_open && hooks && infected::controls::is_unlocked_gameplay() &&
        (infected::controls::hook_drive_fresh() || infected::controls::hook_tick_fresh())) {
        out.analog_x = 128u;
        out.analog_y = 128u;
    } else {
        out.analog_x = padlayout::pack_stick_u8(left.x);
        out.analog_y = padlayout::pack_stick_u8(left.y);
    }
    out.right_x = packed_rx;
    out.right_y = packed_ry;
    return true;
}

bool audio_open_44k() {
    plat::AudioParams p;
    p.sample_rate = 44100;
    return plat::audio_open(p);
}
size_t audio_push(const int16_t* frames, size_t count) { return plat::audio_write(frames, count); }
// Pull mode (the Vita): the pump thread asks for exactly what the hardware needs, so the guest's clock never has to match the device's.
size_t audio_pull(int16_t* out, size_t frames) {
    portablekit::audio::AudioSink::instance().pull(out, frames);
    return frames;
}
// The least lead over the device any of the game's audio producers had when it last wrote (frames; -1 when none wrote for a few
// tenths of a second: a pause, a silent screen), for the pump's clock follower. It is the margin of the producer nearest to being
// found behind the device and restarted.
int64_t audio_fill() { return portablekit::audio::AudioSink::instance().telemetry().lead; }
// The lead the clock follower settles at: the sink's cushion (its restart margin), which grows after real underruns.
int64_t audio_target() { return (int64_t)portablekit::audio::AudioSink::instance().telemetry().cushion; }
// sceKernelPowerTick of the game: the console's own timers get the tick, at most twice a second. It holds off auto suspend; whether
// the display may dim is the keep-awake mode's business (app_main.cpp), not the game's tick type.
void kp_power_tick(uint32_t) { plat::power_tick(500); }
void on_resume() {
    portablekit::IsoImage::notify_resumed();
    portablekit::gpu::HdPackFile::notify_resumed();
    portablekit::movie::Mp4Reader::notify_resumed();
}
void on_suspend_early() { portablekit::Kernel::note_host_suspended(); }
void on_resume_early() { portablekit::Kernel::note_host_resumed(); }
void audio_close_dev() { plat::audio_close(); }
void audio_gain(float g) { plat::audio_set_volume(g); }
void audio_pause_dev(bool p) { plat::audio_set_paused(p); }

}  // namespace

void install_platform_hooks() {
    if (!g_kernel_event) g_kernel_event = plat::event_create(/*auto_reset=*/true, /*initially_signalled=*/false);
    portablekit::KernelPlatform kp;
    kp.monotonic_us = &kp_monotonic_us;
    kp.wait_event = &kp_wait;
    kp.sleep_us = &kp_sleep_us;
    kp.signal_event = &kp_signal;
    kp.power_tick = &kp_power_tick;   // plat::power_tick does nothing when config.txt power_tick=0
    portablekit::set_kernel_platform(kp);

    portablekit::gpu::GeWorkerPlatform gw;
    gw.event_create = &gw_event_create;
    gw.event_destroy = &gw_event_destroy;
    gw.event_wait = &gw_event_wait;
    gw.event_signal = &gw_event_signal;
    gw.thread_start = &gw_thread_start;
    gw.thread_join = &gw_thread_join;
    gw.pin_current_thread = &gw_pin_current;
    gw.monotonic_us = &kp_monotonic_us;
    gw.helper_core = plat::core3_usable() ? 3 : -1;   // the prep stage (config.txt ge_prep_stage): only on a core of its own, never beside the walker
    portablekit::gpu::set_ge_worker_platform(gw);

    // The movie player decodes one picture ahead on core 2 (idle while a movie plays: the geometry thread has nothing to walk).
    portablekit::movie::DecodeThreadPlatform dp;
    dp.event_create = &gw_event_create;
    dp.event_destroy = &gw_event_destroy;
    dp.event_wait = &gw_event_wait;
    dp.event_signal = &gw_event_signal;
    dp.thread_start = &gw_thread_start;
    dp.thread_join = &gw_thread_join;
    dp.core = plat::helper_core();   // core 3 when the system lets the application use it, else core 2 beside the walker
    portablekit::movie::set_decode_thread_platform(dp);

    portablekit::IoThreadPlatform io;
    io.event_create = &gw_event_create;
    io.event_destroy = &gw_event_destroy;
    io.event_wait = &gw_event_wait;
    io.event_signal = &gw_event_signal;
    io.thread_start = &io_thread_start;
    io.thread_join = &gw_thread_join;
    io.core = plat::helper_core();
    io.priority = 8;
    portablekit::set_io_thread_platform(io);
    plat::logf("io: the disc read-ahead worker will run on core %d at low priority (config.txt io_cache=0 reads the disc as before)", io.core);

    portablekit::gpu::HdThreadPlatform hd;
    hd.event_create = &gw_event_create;
    hd.event_destroy = &gw_event_destroy;
    hd.event_wait = &gw_event_wait;
    hd.event_signal = &gw_event_signal;
    hd.thread_start = &io_thread_start;
    hd.thread_join = &gw_thread_join;
    hd.sleep_us = &hd_sleep_us;
    hd.core = plat::helper_core();
    hd.priority = 16;   // Lowest priority on helper core so background HD texture builds never starve disc I/O (8) or GE walking (-12).
    portablekit::gpu::set_hd_thread_platform(hd);
    plat::logf("hdtex: the async texture loader will run on core %d at low priority", hd.core);

    portablekit::set_pad_provider(&pad_read);

    portablekit::audio::AudioOutput out;
    // config.txt audio_follow=0: the pump keeps the device's own rate (no clock follower), to compare by ear and by the stat line.
    out.pulls = plat::audio_set_source(&audio_pull, app::cfg_bool("audio_follow", true) ? &audio_fill : nullptr, &audio_target);   // false on the desktop null sink, which keeps the push model
    out.open = &audio_open_44k;
    out.write = &audio_push;
    out.close = &audio_close_dev;
    out.set_gain = &audio_gain;
    out.set_paused = &audio_pause_dev;
    portablekit::audio::set_audio_output(out);
    plat::resume_handler_add(&on_resume);   // after a suspend the disc image is opened again before its next read
    plat::suspend_handler_add(&on_suspend_early);
    plat::resume_early_handler_add(&on_resume_early);   // guest clock re-based, power callbacks told, before the 300 ms settle of the others
    app::movie_hwdec_install();   // SceAvcdec for the game's own movies (config movie_hwdec, default off); FFmpeg stays the fallback
    app::hd_movie_install();   // the hardware source of the HD replacement movies (nothing is loaded until one is opened)
    plat::logf("hooks: kernel clock/idle, pad provider and audio output (%s) bound to the platform layer", out.pulls ? "pulled by the device" : "pushed");
}

void shutdown_platform_hooks() {
    if (plat::audio_is_open()) plat::audio_close();
}

}  // namespace app
