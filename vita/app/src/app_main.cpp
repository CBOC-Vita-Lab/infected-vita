// app_main.cpp - Infected for the PS Vita: start-up, boot flow and the main loop.
//
//   1. platform layer, log, config.txt (exported to the environment), stdout/stderr -> log
//   2. clocks, vitaGL and the boot screen
//   3. game data check (the .iso in ux0:data/infected/, Infected.iso or any name that looks like it)
//   4. guest arena, runtime, executable from the disc, system (HLE, kernel, renderer), pad script
//   5. the scheduler (portablekit::kernel().run_main()) until the runtime stops
//   6. clean exit, or the fatal-error screen with the message and the guest PC
//
// The same PortableKit sources as the desktop build run underneath; everything Vita specific is here, in the platform layer
// (vita/platform/vita) and behind the seams listed in app_platform_hooks.h.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exception>
#include <mutex>
#include <stdexcept>
#include <string>

#include "app_adhoc_vita.h"
#include "app_bench.h"
#include "app_boot_art.h"
#include "app_boot_guard.h"
#include "app_config.h"
#include "app_fatal.h"
#include "app_install.h"
#include "app_iso.h"
#include "app_livearea_sync.h"
#include "app_log.h"
#include "app_memory.h"
#include "app_pad_script.h"
#include "app_platform_hooks.h"
#include "app_prof.h"
#include "app_settings.h"
#include "app_stdio_lock.h"
#include "app_status.h"
#include "app_ui.h"
#include "loading/loading_screen.hpp"
#include "platform.h"
#include "shader_sentinel.h"
#include "vita_diag_tstat.h"
#include "vita_fasttls.h"
#include "vita_rend_arena.h"
#include "vita_runtime_fixes.h"

#include "kernel/kernel.hpp"
#include "infected_bot.hpp"
#include "infected_controls.hpp"
#include "overlay/overlay_host.hpp"
#include "perf/bringup_stats.hpp"
#include "profile.hpp"
#include "system.hpp"

#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/guest_memory.hpp"
#include "psprecomp/runtime.hpp"
#if defined(INFECTED_AOT_ONLY)
#include "psprecomp/arm_aot.hpp"
#include "infected_native.hpp"
#include "psprecomp/exec.hpp"
extern "C" bool infected_kubridge_available(void);
#include "psprecomp/sha256.hpp"
#endif
#include "gpu/ge_worker.hpp"
#include "gpu/split_renderer.hpp"
#include "hle/hle_common.hpp"   // mpeg_active()

extern psprecomp::AllegrexContext g_cpu;   // exec.cpp: the one live register file

// Provided by the lean library's table (reads LEAN_NO_HOOKS: "memcpy,memset,strcmp" or "all" switches its native replacements off).
extern "C" void lean_init_hooks_from_env(void) __attribute__((weak));
extern "C" void infected_pgo_shutdown(void) __attribute__((weak));

namespace {

#if defined(INFECTED_AOT_ONLY)
psprecomp::arm_aot::AotProgram g_aot_program;

struct AotHookDef {
    std::uint32_t guest_pc;
    const char* name;
};

constexpr AotHookDef kInfectedAotHooks[] = {
    // 7 libc/util
    {0x08A2F228u, "memcpy"},
    {0x08A2F47Cu, "strcmp"},
    {0x08A2F2FCu, "memset"},
    {0x08A2F53Cu, "strlen"},
    {0x08A2F4B0u, "strcpy"},
    {0x08987248u, "memzero_check"},
    {0x08A24A98u, "highbit9"},
    // 16 softfp/div64
    {0x08A3C0CCu, "muldf3"},
    {0x08A3CB0Cu, "truncdfsf2"},
    {0x08A3BFF0u, "adddf3"},
    {0x08A3BC5Cu, "extendsfdf2"},
    {0x08A3C058u, "subdf3"},
    {0x08A3C668u, "cmpdf2"},
    {0x08A3C444u, "divdf3"},
    {0x08A3C8E4u, "floatsidf"},
    {0x08A3CA94u, "negdf2"},
    {0x08A3C9C0u, "fixdfsi"},
    {0x08A3B124u, "udivdi3"},
    {0x08A3AB50u, "divdi3"},
    {0x08A3C6C4u, "cmpdf2"},
    {0x08A3C7D4u, "cmpdf2"},
    {0x08A3C85Cu, "cmpdf2"},
    {0x08A3C74Cu, "gtdf2"},
    // 21 libm
    {0x089B2598u, "sqrtf"},
    {0x089B0294u, "cosf"},
    {0x089B04D0u, "sinf"},
    {0x089B03A4u, "fabsf"},
    {0x089B1AA4u, "atan2f"},
    {0x089B0F14u, "pow"},
    {0x089B0004u, "fabs"},
    {0x089B16ACu, "sqrt"},
    {0x089B1C08u, "logf"},
    {0x089B05E4u, "tanf"},
    {0x089B1DACu, "powf"},
    {0x089B0D38u, "log"},
    {0x089B96E0u, "atanf"},
    {0x089B0938u, "exp"},
    {0x089B29E0u, "acos"},
    {0x089B336Cu, "asin"},
    {0x089B1834u, "acosf"},
    {0x089B196Cu, "asinf"},
    {0x089B0B7Cu, "fmod"},
    {0x089B003Cu, "floor"},
    {0x089B03BCu, "floorf"},
};
static_assert(sizeof(kInfectedAotHooks) / sizeof(kInfectedAotHooks[0]) == 44u,
              "expected 44 native hook overrides");
#endif

struct EmbeddedNid {
    const char* library;
    std::uint32_t nid;
    const char* name;
};
constexpr EmbeddedNid kEmbeddedNids[] = {
#include "nid_table.inc"
};

void apply_config_defaults() {
    // Runtime defaults for the handheld; config.txt overrides any of them (keys are INFECTED_<NAME>, case-insensitive).
    app::config_default("CLOCK", "realtime");           // the kernel's clock follows the device (the virtual clock is for desktop runs)
    app::config_default("GL_USE_GLCLEAR", "0");          // vitaGL's glClear is a full-screen draw that ignores glColorMask: the renderer's own masked quad is right (and Vita3K does not run vitaGL's clear at all)
    app::config_default("DATA_DIR", "ux0:data/infected/");   // settings.ini / settings.txt and the framework's user data directory
    app::config_default("STALL_WATCHDOG", "0");          // the watchdog needs a host thread; the status line shows a stall as flips=+0
    // vitaGL patch 0003: GXM program, texture and stream calls that set what the draw before set are left out. On the console
    // vitaGL's share of the GL thread went from 4.6-7.4 to 4.2 ms a frame with the same pictures (README-VITA.md).
    app::config_default("GL_VGL_SKIP_REDUNDANT", "1");
    // Transformed draws are written without the vertex fields their program never reads (36 bytes lit, 24 unlit, instead of
    // 40): 15 % fewer vertex and index bytes a frame in a mission, identical pictures on the PC replay. Not yet timed on the
    // console; gl_compact_vertices=0 in config.txt turns it off. The renderer's own default stays off (desktop builds).
    app::config_default("GL_COMPACT_VERTICES", "1");
    app::config_default("GL_GPU_SKIN", "1");
    app::config_default("GL_STATIC_VBO", "1");
    app::config_default("GL_HD_RELEASE_BATCH", "8");
    app::config_default("GL_STATIC_UPLOAD_BUDGET", "24");
    // Forward explicit config.txt gl_msaa= override into GlRenderer so selective per-FBO MSAA honours it.
    if (const char* msaa = app::cfg_get("gl_msaa"); msaa != nullptr && *msaa != '\0')
        app::config_default("GL_MSAA_OVERRIDE", msaa);
}

plat::GlParams gl_params_from_config(bool safe_mode) {
    plat::GlParams p;
    p.width = 960;
    p.height = 544;
    p.msaa = safe_mode ? 0 : app::settings::msaa_samples();     // gl_msaa= in config.txt, else gfx.antialiasing
    p.selective_msaa = app::cfg_bool("gl_selective_msaa", true);
    p.direct_fbo0_msaa = !safe_mode && app::cfg_bool("gl_direct_fbo0", true);
    p.vsync = app::settings::vsync();           // gl_vsync= in config.txt, else perf.frame_cap (off = not synchronised)
    p.display_buffers = (int)app::cfg_int("gl_buffers", 3);
    p.ram_pool_mib = (int)app::cfg_int("gl_ram_pool_mib", 32);
    p.cdram_pool_mib = (int)app::cfg_int("gl_cdram_pool_mib", -1);
    p.vdm_ring_kib = (int)app::cfg_int("gl_vdm_kib", 256);
    p.vertex_ring_kib = (int)app::cfg_int("gl_vertex_kib", 2048);
    p.fragment_ring_kib = (int)app::cfg_int("gl_fragment_kib", 1024);
    p.usse_ring_kib = (int)app::cfg_int("gl_usse_kib", 64);
    p.scratch_for_stream = !safe_mode && app::cfg_bool("gl_cached_stream", true);
    // Off since 29 Dec 2026: the execution profile of a mission counts 53,010 hits in 750,966 looked-up vertex blocks (7 %) and 3,043 in 120,498 fragment
    // blocks, while each miss hashes the block and copies it a second time. The reuse of the block set last (UNIREUSE) stays.
    p.unihist = app::cfg_bool("gl_unihist", false);
    {
        const int stream_kib = (int)app::cfg_int("gl_cached_stream_kib", 3072);
        p.cached_stream_kib = stream_kib > 0 ? (uint32_t)stream_kib : 0u;
    }
    p.circular_pool_mib = (int)app::cfg_int("gl_circular_pool_mib",
                                            (p.scratch_for_stream && p.cached_stream_kib > 0) ? 8 : 16);
    p.wrcopy_mode = (int)app::cfg_int("gl_wrcopy", 3);
    p.shark_opt_level = safe_mode ? 1 : (int)app::cfg_int("gl_shark_opt", 3);
    p.shark_fastmath = app::cfg_bool("gl_shark_fastmath", true);
    p.shark_fastprecision = app::cfg_bool("gl_shark_fastprecision", true);
    p.shark_fastint = app::cfg_bool("gl_shark_fastint", true);
    p.rt_scenes_display = (int)app::cfg_int("gl_rt_scenes", 4);                  // 0 = vitaGL's default (1)
    p.rt_scenes_fbo = (int)app::cfg_int("gl_rt_scenes_fbo", p.rt_scenes_display);
    p.shader_cache_dir = "shader_cache";
    return p;
}

bool is_normal_stop(const std::string& reason) {
    if (reason.empty()) return true;
    return reason.find("limit") != std::string::npos || reason.find("quit") != std::string::npos ||
           reason.find("MAX_FRAMES") != std::string::npos || reason.find("bench complete") != std::string::npos || reason.find("window closed") != std::string::npos;
}

}  // namespace

namespace {
struct GuestRun {
    std::string error;
};
// The guest executor: the kernel's scheduler on its own thread (core 0). An exception ends the run; main() reports it.
void guest_thread_main(void* arg) {
    infected_vfp_enable_ftz();
    GuestRun* run = static_cast<GuestRun*>(arg);
    try {
        portablekit::kernel().run_main();
    } catch (const std::exception& e) {
        run->error = std::string("exception: ") + e.what();
        portablekit::kernel().runtime().stop(run->error);
    }
}
// What the primitives the threads lean on cost on this console, measured once at start (config cost_probe=1: on). Each
// one is a system call or a lock on a hot path (a clock read per timed scope, a signal per queued job), so the numbers
// say what a per-draw use of them costs. A few milliseconds in all.
thread_local int t_probe = 0;
void log_platform_costs() {
    constexpr int kN = 4000;
    const auto per_call_us = [](uint64_t start, int n) { return (double)(plat::now_us() - start) / n; };
    uint64_t t = plat::now_us();
    volatile uint64_t sink = 0;
    for (int i = 0; i < kN; i++) sink = sink + plat::now_us();
    const double clock_us = per_call_us(t, kN);
    plat::Event* e = plat::event_create(/*auto_reset=*/true, /*initially_signalled=*/false);
    t = plat::now_us();
    for (int i = 0; i < kN; i++) plat::event_signal(e);
    const double signal_us = per_call_us(t, kN);
    t = plat::now_us();
    for (int i = 0; i < kN; i++) (void)plat::event_wait(e, 0);
    const double poll_us = per_call_us(t, kN);
    plat::event_destroy(e);
    std::mutex m;
    t = plat::now_us();
    for (int i = 0; i < kN; i++) {
        m.lock();
        m.unlock();
    }
    const double mutex_us = per_call_us(t, kN);
    t = plat::now_us();
    for (int i = 0; i < kN * 10; i++) t_probe = t_probe + 1;
    const double tls_ns = per_call_us(t, kN * 10) * 1000.0;
    (void)sink;
    plat::logf("costs: clock read %.2f us | event signal %.2f us, poll %.2f us | std::mutex lock+unlock %.2f us | thread_local "
               "access %.0f ns",
               clock_us, signal_us, poll_us, mutex_us, tls_ns);
}
}  // namespace

int main(int, char**) {
    infected_vfp_enable_ftz();
    plat::InitParams ip;
    ip.set_max_clocks = true;       // raise clocks immediately so early boot I/O & hashing run at max clocks
    plat::init(ip);
    plat::power_set_keep_awake_mode(plat::KeepAwakeMode::Active);   // guard cold boot & shader compile against 15.2s auto-suspend
    plat::logf("Infected for PS Vita | built " __DATE__ " " __TIME__ " | title %s | newlib heap %u MiB", INFECTED_VITA_TITLEID,
               (unsigned)NEWLIB_HEAP_MIB);

    app::config_load("config.txt");
    apply_config_defaults();
    if (!app::cfg_bool("vfp_ftz", true)) infected_vfp_set_ftz_enabled(0);
    if (!app::cfg_bool("fast_tls", true)) infected_fast_tls_set_enabled(0);
    plat::logf("fasttls: status=%d delta=%+d emutls=%d%s%s | vfp_ftz=%d",
               infected_fast_tls_status(), infected_fast_tls_delta(), infected_fast_tls_emutls_on(),
               infected_fast_tls_reason()[0] ? " reason=" : "", infected_fast_tls_reason(),
               infected_vfp_ftz_enabled());
    if (app::cfg_bool("log_sync", false)) plat::log_set_sync(true);
    // One lock around the C stdio writes and around fopen/fclose (newlib's FILE is not safe for two threads); config.txt stdio_lock=0 / fopen_lock=0.
    app::stdio_lock_configure(app::cfg_bool("stdio_lock", true), app::cfg_bool("fopen_lock", true), app::cfg_bool("stdio_timing", false));
    plat::logf("stdio: writes %s, fopen/fclose %s (timing %s)", app::cfg_bool("stdio_lock", true) ? "under one lock" : "unlocked (stdio_lock=0)",
               app::cfg_bool("fopen_lock", true) ? "under one lock" : "unlocked (fopen_lock=0)",
               app::cfg_bool("stdio_timing", false) ? "on" : "off");
    app::log_redirect_streams();
    app::install_terminate_handler();
    plat::logf("config:\n%s", app::config_dump().c_str());

    app::BootGuardState boot_guard{};
    const bool safe_mode = app::cfg_bool("boot_guard", true) && app::boot_guard_begin(&boot_guard);
    if (safe_mode) {
        plat::logf("boot_guard: SAFE MODE after %u consecutive unfinished boots (disabling core3, msaa, cached stream, rend arena)",
                   (unsigned)boot_guard.attempts);
    }

    if (!safe_mode && app::cfg_bool("rend_arena", true)) {
        const size_t walker_bytes = (size_t)app::cfg_int("rend_arena_walker_kib", 10240) * 1024u;
        const size_t default_decode_kib = app::cfg_bool("ge_core3_pipe", false) ? 8192u : 0u;
        const size_t decode_bytes = (size_t)app::cfg_int("rend_arena_decode_kib", (int)default_decode_kib) * 1024u;
        const size_t gl_bytes = (size_t)app::cfg_int("rend_arena_gl_kib", 12288) * 1024u;
        const int ok = infected_rend_arena_init3(walker_bytes, decode_bytes, gl_bytes);
        plat::logf("rend_arena: %s (walker %u KiB, decode %u KiB, gl %u KiB)", ok ? "on" : "failed",
                   (unsigned)(walker_bytes / 1024u), (unsigned)(decode_bytes / 1024u), (unsigned)(gl_bytes / 1024u));
    }

    app::settings::init();   // settings.txt (the in-game menu's file) before vitaGL: the multisampling is read from it
    // The fourth core, when a plugin lets the application have it: the helper threads (audio pump, movie decoder, GC thread of vitaGL,
    // watchdog) go there and leave core 2 to the display-list walker. config.txt core3=0 keeps them where they were.
    plat::core3_retry_set((int)app::cfg_int("core3_retries", 20));   // tries of the core-3 probe
    plat::core3_watch_set(app::cfg_bool("core3_watchdog", true));
    plat::power_tick_set(app::cfg_bool("power_tick", true));
    plat::pad_set_fresh(app::cfg_bool("pad_fresh", false));
    plat::audio_policy_set(app::cfg_bool("audio_fade", true), app::cfg_bool("audio_retry", true));
    plat::core3_allow(!safe_mode && app::cfg_bool("core3", true));
    plat::core3_unlock_allow(!safe_mode && app::cfg_bool("core3_unlock", true));
    const bool c3_ok = plat::core3_usable();
    infected_pthread_set_helper_mask(c3_ok ? (0x00040000 | 0x00080000) : 0x00040000);   // keep std::thread helpers off Core 0 & Core 1
    plat::logf("cores: helper threads on core %d (core 3 %s)", plat::helper_core(), c3_ok ? "usable" : "not available");
    // The log is written by a thread of its own from here on (helper core, lowest priority); config.txt log_async=0 or log_sync=1 write in the caller.
    if (app::cfg_bool("log_async", true) && !app::cfg_bool("log_sync", false)) plat::log_async_start(plat::helper_core());
    app::settings::log_non_default();
    // Suspend and resume: the power callback re-checks the clock, core 3, the audio port and the disc image after the console slept.
    if (app::cfg_bool("resume_handling", true)) plat::power_callbacks_start();
    app::diag::init();   // opt-in tstat=1 / sampler=1 (zero threads when off)
    app::livearea_sync::sync();   // skips automatically when art/livearea_autogen.stamp is present
    if (app::adhoc::enabled()) app::adhoc::init();
    plat::logf("power: sceKernelPowerTick %s (config.txt power_tick); audio fade %s, port retry %s (audio_fade, audio_retry); core-3 watchdog %s, %d probe tries",
               app::cfg_bool("power_tick", true) ? "keeps the screen awake" : "off", app::cfg_bool("audio_fade", true) ? "on" : "off",
               app::cfg_bool("audio_retry", true) ? "on" : "off", app::cfg_bool("core3_watchdog", true) ? "on" : "off", (int)app::cfg_int("core3_retries", 20));

    if (!ip.set_max_clocks && app::cfg_bool("clocks", true)) plat::clocks_set_max();
    if (app::cfg_bool("cost_probe", false)) log_platform_costs();
    {
        // If a single-file VGXPACK1 shader pack is shipped in app0:shader_cache/shaders.vgxpack, vitaGL loads it directly
        // into RAM with zero SD churn; only copy loose shipped .gxp files when no shader pack is present.
        const bool has_pack = plat::file_exists(plat::Root::App, "shader_cache/shaders.vgxpack");
        if (!has_pack) {
            const int shipped = plat::dir_copy_tree("shader_cache", "shader_cache", false);
            plat::logf("shader cache: %d shipped file(s) copied to the data folder", shipped < 0 ? 0 : shipped);
        } else {
            plat::logf("shader cache: using in-memory app0:shader_cache/shaders.vgxpack (skipping loose copy)");
        }
        // The shipped list of shader programs is the package's own: a newer package's list replaces an older one (the programs
        // this console linked are in shader_variants.txt beside it, which the renderer reads as well).
        void* list = nullptr;
        size_t list_size = 0;
        if (plat::file_read_all(plat::Root::App, "shader_cache/variants.txt", &list, &list_size)) {
            bool up_to_date = false;
            const int64_t existing_sz = plat::file_size_of(plat::Root::Data, "shader_cache/variants.txt");
            if (existing_sz >= 0 && static_cast<size_t>(existing_sz) == list_size) {
                void* cur = nullptr;
                size_t cur_size = 0;
                if (plat::file_read_all(plat::Root::Data, "shader_cache/variants.txt", &cur, &cur_size)) {
                    up_to_date = (cur_size == list_size && memcmp(list, cur, list_size) == 0);
                    free(cur);
                }
            }
            if (up_to_date) {
                plat::logf("shader cache: program list (%u bytes) already up to date", (unsigned)list_size);
            } else {
                plat::dir_make(plat::Root::Data, "shader_cache");
                const bool written = plat::file_write_all(plat::Root::Data, "shader_cache/variants.txt", list, list_size);
                plat::logf("shader cache: the shipped program list (%u bytes) %s", (unsigned)list_size, written ? "is in place" : "could NOT be written");
            }
            free(list);
        }
    }
    plat::logf("%s", app::memory_line().c_str());

    // ---- the screen first, so every later failure can be shown
    {
        plat::dir_make(plat::Root::Data, "shader_cache");
        char shader_cache_dir[256];
        if (!plat::path_resolve(plat::Root::Data, "shader_cache", shader_cache_dir, sizeof(shader_cache_dir))) {
            snprintf(shader_cache_dir, sizeof(shader_cache_dir), "ux0:data/infected/shader_cache");
        }
        app::shader_sentinel::init(shader_cache_dir);
    }
    const bool gl_ok = plat::gl_init(gl_params_from_config(safe_mode));
    if (!gl_ok) plat::logf("vitaGL did not start; nothing can be shown on screen");
    app::ui::init();
    app::ui::boot_title("Infected  (PS Vita port)");
    app::boot_art::load_cached();   // the disc's own picture behind the messages, when the last start made it
    app::ui::loading_begin();       // the loading bar over it (PortableKit host/loading); ends at the game's first picture (ui_loading_bar=0: the old text screen)
    app::ui::loading_phase("Getting ready", 0.0f, 0.03f, false, 2.0f);
    app::ui::boot_line("Starting...");
    app::install_retroflow_art();
    if (!plat::gl_shader_compiler_available()) {
        // Not an error: the shipped shader cache serves the game's shaders. Say it in the player's words, on screen and in the log.
        static const char kNoCompiler[] = "No shader compiler. Optional: install it with ShaRKBR33D for the rarely used effects.";
        plat::logf("boot: %s", kNoCompiler);
        app::ui::boot_line("%s", kNoCompiler);
    }
    app::ui::boot_line("%s", app::memory_line().c_str() + 5);
    {
        const std::string low = app::memory_warning();
        if (!low.empty()) {
            plat::logf("boot: %s", low.c_str());
            app::ui::boot_line("%s", low.c_str());
        }
    }

    const std::string mode = app::bench_mode();
    if (mode == "ge_replay") {
        const int rc = app::bench_ge_replay();
        app::boot_guard_mark_healthy();
        plat::shutdown();
        plat::exit_process(rc);
    }
    if (mode == "cpu") app::bench_cpu_setup();
    if (mode == "play") app::bench_play_setup();

    // ---- the game data
    const std::string disc_name = app::find_disc_name();   // Infected.iso, or the one .iso that looks like it
    const app::IsoCheck iso = app::iso_check(disc_name.c_str());
    if (iso.status != app::IsoStatus::Ok) {
        app::ui::boot_line("Game data problem: %s", iso.message.c_str());
        app::boot_guard_mark_healthy();   // not a crash: the settings are not at fault
        app::fatal("Game data not usable", iso.message);
    }

    bool shader_harvest_early_exit = false;
    try {
        // ---- guest memory, runtime, executable
        app::ui::loading_phase("Preparing memory", 0.14f, 0.16f, false, 2.0f);
        app::ui::boot_line("Allocating the 66 MiB guest arena");
        psprecomp::ArenaProvider provider;
        provider.allocate = &app::arena_allocate;
        provider.release = &app::arena_release;
        psprecomp::set_arena_provider(provider);

        psprecomp::Elf32Image elf = psprecomp::Elf32Image::from_bytes(iso.boot_bin, "disc0:/PSP_GAME/SYSDIR/BOOT.BIN");
        const std::uint32_t load_base = portablekit::game().load_base;
        const std::uint32_t ram_bytes = portablekit::game().guest_ram_bytes;
        if (elf.required_ram_size(load_base) > ram_bytes) throw psprecomp::Error("the executable needs more guest memory than the profile declares");

        psprecomp::Runtime runtime(ram_bytes);
        struct RuntimeGuard {
            ~RuntimeGuard() {
                app::status::set_runtime(nullptr);
                app::status::shutdown();
                app::shutdown_platform_hooks();
#if defined(INFECTED_AOT_ONLY)
                psprecomp::exec_set_lean_table(nullptr, 0u);
                g_aot_program.reset();
#endif
            }
        } runtime_guard;
        for (const EmbeddedNid& entry : kEmbeddedNids) runtime.nids().add(entry.library, entry.nid, entry.name);
        (void)elf.load_and_relocate(runtime.memory(), load_base);
#if defined(INFECTED_AOT_ONLY)
        if (!psprecomp::arm_aot::ExecCodeBuffer::available() || !infected_kubridge_available()) {
            static constexpr char kNoKubridge[] =
                "kubridge.skprx is required for Vita-only AOT mode. "
                "Install kubridge.skprx under *KERNEL in ur0:tai/config.txt and reboot.";
            app::ui::boot_line("%s", kNoKubridge);
            app::boot_guard_mark_healthy();   // not a crash: the settings are not at fault
            app::fatal("kubridge.skprx required", kNoKubridge);
        }

        psprecomp::arm_aot::AotCompileOptions aot_opts;
        if (!app::cfg_bool("aot_no_cache", false)) {
            char cache_path_buf[256];
            if (plat::path_resolve(plat::Root::Data, "aot_cache_v1.bin", cache_path_buf, sizeof(cache_path_buf))) {
                aot_opts.cache_path = cache_path_buf;
            } else {
                aot_opts.cache_path = "ux0:data/infected/aot_cache_v1.bin";
            }
        }
        app::prof::aot_options(aot_opts);   // aot_prof=1: function marks, in a cache file of their own
        const std::string elf_hex =
            !iso.boot_sha256.empty() ? iso.boot_sha256 : psprecomp::sha256_bytes(iso.boot_bin);
        (void)psprecomp::arm_aot::parse_sha256_hex(elf_hex, aot_opts.elf_sha256);

        aot_opts.enable_auto_hooks = app::cfg_bool("aot_auto_hooks", false);
        aot_opts.analysis.enable_auto_hooks = aot_opts.enable_auto_hooks;
        aot_opts.auto_inflate_hooks = app::cfg_bool("aot_inflate_hook", true);
        aot_opts.enable_leaf_inlining = !app::cfg_bool("aot_no_inline", false);
        aot_opts.enable_rodata_folding = !app::cfg_bool("aot_no_rodata", false);
        aot_opts.enable_neon_vfpu = !app::cfg_bool("aot_no_neon_vfpu", false);
        aot_opts.mutable_rodata_addrs = {0x08AD16F4u, 0x08ACDF30u, 0x08ACDF60u, 0x08ACDF98u};

        if (!app::cfg_bool("aot_no_hooks", false)) {
            aot_opts.hook_overrides.reserve(sizeof(kInfectedAotHooks) / sizeof(kInfectedAotHooks[0]));
            for (const AotHookDef& hook : kInfectedAotHooks) {
                aot_opts.hook_overrides.emplace(hook.guest_pc, hook.name);
            }
            infected::native::install(runtime.memory(), aot_opts, [](const char* key) { return app::cfg_bool(key, true); },
                                      [](const std::string& line) { plat::logf("%s", line.c_str()); });
        }

        char profile_path[256];
        if (plat::file_exists(plat::Root::Data, "aot_profile.txt") &&
            plat::path_resolve(plat::Root::Data, "aot_profile.txt", profile_path, sizeof(profile_path))) {
            aot_opts.profile_path = profile_path;
        } else if (plat::file_exists(plat::Root::App, "aot_profile.txt") &&
                   plat::path_resolve(plat::Root::App, "aot_profile.txt", profile_path, sizeof(profile_path))) {
            aot_opts.profile_path = profile_path;
        }
        if (!aot_opts.profile_path.empty()) {
            plat::logf("[aot] PGO profile path: %s (parsed on cache miss)", aot_opts.profile_path.c_str());
        }

        std::uint32_t last_milestone = 0u;
        aot_opts.progress_cb = [&last_milestone, compile_phase = false](std::uint32_t done, std::uint32_t total, const char* stage) mutable {
            const std::uint32_t milestone = done / 1000u;
            const bool log_now = done == 0u || done >= total || milestone != last_milestone;
            if (log_now) {
                last_milestone = milestone;
                plat::logf("[aot] %s: %u / %u functions", stage ? stage : "compile", (unsigned)done, (unsigned)total);
            }
            app::boot_guard_slow_begin();   // a compile is on (a cached program never calls this)
            if (total == 0u) return;
            if (app::ui::loading_active()) {
                // The loading screen: a compile is on (a cached program never calls this). Real progress with a remaining-time estimate;
                // it draws at most every 150 ms, whatever the call rate.
                if (!compile_phase) {
                    compile_phase = true;
                    app::ui::loading_phase("Compiling for your Vita", 0.16f, 0.86f, true, 0.0f, "Once after installing or updating. The result is saved for the next time.");
                }
                if (total <= 1u) {
                    app::ui::loading_progress(0.01f, "Analysing the game's code");
                } else {
                    char a[24], b[24], detail[64];
                    portablekit::loading::format_count(done, a, sizeof(a));
                    portablekit::loading::format_count(total, b, sizeof(b));
                    snprintf(detail, sizeof(detail), "%s / %s functions", a, b);
                    app::ui::loading_progress(0.03f + 0.97f * static_cast<float>(done) / static_cast<float>(total), detail);
                }
            } else if (log_now) {
                char label[96];
                snprintf(label, sizeof(label), "AOT %s: %u / %u", stage ? stage : "compile", (unsigned)done, (unsigned)total);
                app::ui::boot_progress(static_cast<float>(done) / static_cast<float>(total), label);
                app::ui::present();
            }
        };

        app::ui::loading_phase("Loading the game's compiled code", 0.16f, 0.86f, false, 4.0f);   // becomes "Compiling for your Vita" when a compile starts
        app::ui::boot_line("Compiling/loading on-device ARMv7 AOT code...");
        psprecomp::arm_aot::AotCompileStats aot_stats{};
        std::string aot_err;
        const bool aot_ok = g_aot_program.compile_or_load(elf, runtime.memory(), load_base, aot_opts, &aot_stats, &aot_err);
        app::boot_guard_slow_end();
        if (!aot_ok) {
            app::ui::boot_progress(-1.0f, "");
            app::ui::boot_line("AOT error: %s", aot_err.c_str());
            app::fatal("On-device AOT failed", aot_err);
        }
        app::ui::boot_progress(-1.0f, "");
        g_aot_program.install_into_exec();
        if (aot_stats.loaded_from_cache)   // the counters below are of a compile; code from the cache has the same hooks ("[native] installed:")
            plat::logf("[aot] loaded_from_cache=1 functions_compiled=%u code_bytes=%u rx_base=0x%08X total_ms=%u",
                       (unsigned)aot_stats.functions_compiled, (unsigned)aot_stats.code_bytes,
                       (unsigned)reinterpret_cast<std::uintptr_t>(g_aot_program.code_base()), (unsigned)aot_stats.total_ms);
        else
            plat::logf("[aot] loaded_from_cache=%d functions_compiled=%u inlined=%u jump_tables_recovered=%u hooks_applied=%u block_hooks=%u/%u vfpu_fast=%u vfpu_fallback=%u code_bytes=%u rx_base=0x%08X total_ms=%u",
                   aot_stats.loaded_from_cache ? 1 : 0,
                   (unsigned)aot_stats.functions_compiled,
                   (unsigned)aot_stats.functions_inlined_sites,
                   (unsigned)aot_stats.jump_tables_recovered,
                   (unsigned)aot_stats.hooks_applied,
                   (unsigned)aot_stats.block_hooks_applied, (unsigned)aot_stats.block_hooks_skipped,
                   (unsigned)aot_stats.vfpu_fast_insns,
                   (unsigned)aot_stats.vfpu_fallback_insns,
                   (unsigned)aot_stats.code_bytes,
                   (unsigned)reinterpret_cast<std::uintptr_t>(g_aot_program.code_base()),
                   (unsigned)aot_stats.total_ms);
        app::ui::boot_line("Executable loaded: entry 0x%08X, %u AOT functions (%s, %u KiB in %u ms)",
                           (unsigned)elf.runtime_entry(load_base),
                           (unsigned)aot_stats.functions_compiled,
                           aot_stats.loaded_from_cache ? "cached" : "compiled",
                           (unsigned)(aot_stats.code_bytes / 1024u),
                           (unsigned)aot_stats.total_ms);
#else
        psprecomp::register_generated_functions(runtime);   // no AOT corpus on the Vita: the lean library registers through g_lean_entry
        app::ui::boot_line("Executable loaded: entry 0x%08X, %lu recompiled functions", elf.runtime_entry(load_base), (unsigned long)runtime.function_count());
#endif

        // ---- platform seams, scripted input, then the system (HLE, kernel, renderer)
        app::install_platform_hooks();
        app::pad_script_setup();
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
        if (lean_init_hooks_from_env != nullptr) lean_init_hooks_from_env();
#pragma GCC diagnostic pop
        // The play-through bot finishes missions and the game saves by itself: it gets a memory stick of its own, never the player's.
        // config.txt ms_dir=NAME names another folder under ux0:data/infected/ (letters, digits, '_' and '-').
        char ms_name[64] = "ms0";
        const char* bot = getenv("INFECTED_BOT");
        if (bot != nullptr && bot[0] != '\0' && bot[0] != '0') snprintf(ms_name, sizeof(ms_name), "ms0_bot");
        const char* ms_dir = getenv("INFECTED_MS_DIR");
        if (ms_dir != nullptr && ms_dir[0] != '\0' && strlen(ms_dir) < sizeof(ms_name) &&
            strspn(ms_dir, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == strlen(ms_dir))
            snprintf(ms_name, sizeof(ms_name), "%s", ms_dir);
        plat::dir_make(plat::Root::Data, ms_name);
        plat::logf("memory stick: %s", ms_name);
        portablekit::ProfilePaths paths;
        char disc[256];
        plat::path_resolve_data_fallback(disc_name.c_str(), disc, sizeof(disc));
        paths.disc_image = disc;
        char ms0[256];
        plat::path_resolve(plat::Root::Data, ms_name, ms0, sizeof(ms0));
        paths.memory_stick = ms0;

#if defined(INFECTED_AOT_ONLY)
        app::ui::loading_phase("Starting the system", 0.86f, 0.95f, false, 6.0f);
#else
        app::ui::loading_phase("Starting the system", 0.16f, 0.95f, false, 6.0f);   // static build: no compile phase
#endif
        app::ui::boot_line("Installing the system (kernel, HLE, renderer)");
        portablekit::install_system(runtime, elf, paths);
        app::status::set_runtime(&runtime);
        app::status::install();
        app::prof::install(runtime);   // core0_stats, hle_prof, the profiler's timed dump (all off by default)
        if (mode == "play") app::bench_play_start();
        {
            static bool first_flip_seen = false;
            static bool boot_healthy_marked = false;
            portablekit::kernel().add_vblank_hook([] {
                const uint64_t flips = portablekit::bringup::flip_count();
                if (!first_flip_seen && flips > 0) {
                    first_flip_seen = true;
                    app::ui::boot_hide();
                    plat::logf("first guest flip at %llu ms", (unsigned long long)(plat::now_us() / 1000));
                    plat::logf("%s", app::memory_line().c_str());
                }
                if (!boot_healthy_marked && flips >= 120) {
                    boot_healthy_marked = true;
                    app::boot_guard_mark_healthy();
                }
            });
        }
        // OLED-safe keep-awake: the display stays on while a mission or a movie runs (a cutscene takes no input for
        // minutes), while loading and under the bot or a pad script. In menus, pause and the settings menu it may dim.
        // Not left to the game's own tick: its audio thread ticks "everything" whatever is on the screen.
        {
            const char* ps = getenv("INFECTED_PAD_SCRIPT");
            static const bool kAutoInput = infected::bot::status().enabled || (ps != nullptr && ps[0] != '\0');
            portablekit::kernel().add_vblank_hook([] {
                const bool menu_open = portablekit::overlay_host::menu().is_open();
                const bool keep_active = !menu_open && (app::ui::loading_active() || kAutoInput ||
                                                        infected::controls::is_live_gameplay() || portablekit::mpeg_active());
                plat::power_set_keep_awake_mode(keep_active ? plat::KeepAwakeMode::Active : plat::KeepAwakeMode::Idle);
                if (keep_active) plat::power_tick(1000);
            });
        }
        app::settings::install_appliers();   // perf.cpu_clock, display sync; the touch corner opens the menu
        app::ui::loading_phase("Starting the game", 0.95f, 0.995f, false, 12.0f);
        app::ui::boot_line("Starting the game (%s)", portablekit::kernel().realtime() ? "realtime clock" : "virtual clock");
        plat::logf("%s", app::memory_line().c_str());
        plat::log_request_flush();

        if (app::cfg_int("shader_harvest", 0) != 0) {
            plat::logf("shader_harvest: precompiling all listed variants and post passes on GL thread...");
            if (portablekit::gpu::Renderer* r = portablekit::gpu::innermost(portablekit::media_renderer())) {
                int steps = 0;
                while (r->warm_up_step(1000000u)) {
                    if ((++steps % 25) == 0) {
                        plat::logf("shader_harvest: %d steps done...", steps);
                        plat::log_request_flush();
                    }
                }
                plat::logf("shader_harvest: complete (%d steps)", steps);
                plat::log_request_flush();
            }
            if (app::cfg_int("shader_harvest_exit", 0) != 0) {
                shader_harvest_early_exit = true;
            }
        }

        if (!shader_harvest_early_exit) {
#if defined(INFECTED_AOT_ONLY)
            app::prof::sampler_start(g_aot_program);
#endif
            // ---- run: the guest on core 0, the GE list walk + GL submission on core 1 (this thread owns the GL context);
            // perf.threaded_renderer=off (settings.txt) or threaded_renderer=0 (config.txt) runs everything on this thread as before.
            const bool want_threaded = portablekit::gpu::ge_worker_setting_enabled() && mode != "ge_replay";
            bool ran_threaded = false;
            if (want_threaded) {
                GuestRun guest{};
                if (portablekit::gpu::SplitRenderer* split = portablekit::gpu::split_of(portablekit::media_renderer())) {
                    // config.txt ge_split=1: the list walk and vertex decode on core 2, GL submission on core 1 (this thread).
                    plat::logf("threaded renderer: guest executor on core 0, GE list walker on core 2, GL thread on core 1");
                    ran_threaded = split->run(portablekit::gpu::ge_worker(), &guest_thread_main, &guest, 0, 1024 * 1024, 2, 1024 * 1024, 1);
                } else {
                    plat::logf("threaded renderer: guest executor on core 0, GE thread on core 1");
                    ran_threaded = portablekit::gpu::ge_worker().run_with_guest_thread(&guest_thread_main, &guest, 0, 1024 * 1024, 1);
                }
                if (ran_threaded && !guest.error.empty()) throw std::runtime_error(guest.error);
                if (!ran_threaded) plat::logf("threaded renderer: the guest thread could not be started; running on this thread");
            } else {
                plat::logf("threaded renderer: off");
            }
            if (!ran_threaded) portablekit::kernel().run_main();
            app::prof::finish();
            const std::string reason = runtime.stop_reason();
            plat::logf("runtime stopped: %s", reason.empty() ? "(no reason)" : reason.c_str());
            app::status::report("final");
            plat::logf("%s", app::memory_line().c_str());
            if (mode == "cpu") app::bench_cpu_report(reason.c_str());
            if (!is_normal_stop(reason)) {
                app::status::set_runtime(nullptr);
                app::status::shutdown();
                app::fatal("The game stopped", reason, true, g_cpu.pc);
            }
        }
    } catch (const std::exception& e) {
        app::status::set_runtime(nullptr);
        app::status::shutdown();
        app::fatal("Infected stopped", std::string("exception: ") + e.what(), true, g_cpu.pc);
    }

    if (shader_harvest_early_exit) {
        app::boot_guard_mark_healthy();
        plat::log_request_flush();
        plat::shutdown();
        plat::exit_process(0);
    }

    {
        struct InfectedArenaStats as{};
        infected_rend_arena_stats(&as);
        if (as.enabled) {
            plat::logf("rend_arena: walker allocs=%u peak=%u KiB remote=%u fallback=%u | decode allocs=%u peak=%u KiB remote=%u fallback=%u | gl allocs=%u peak=%u KiB remote=%u fallback=%u",
                       (unsigned)as.walker_allocs, (unsigned)(as.walker_peak_bytes / 1024u), (unsigned)as.walker_remote_frees, (unsigned)as.walker_fallbacks,
                       (unsigned)as.decode_allocs, (unsigned)(as.decode_peak_bytes / 1024u), (unsigned)as.decode_remote_frees, (unsigned)as.decode_fallbacks,
                       (unsigned)as.gl_allocs, (unsigned)(as.gl_peak_bytes / 1024u), (unsigned)as.gl_remote_frees, (unsigned)as.gl_fallbacks);
        }
    }
    app::diag::shutdown();
    app::adhoc::shutdown();
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
    if (infected_pgo_shutdown != nullptr) infected_pgo_shutdown();
#pragma GCC diagnostic pop
    // A stop the player asked for, after a picture was shown, is no failed start (a black screen still leads to Safe Mode).
    if (portablekit::bringup::flip_count() > 0) app::boot_guard_mark_healthy();
    plat::logf("clean exit");
    plat::shutdown();
    plat::exit_process(0);
}
