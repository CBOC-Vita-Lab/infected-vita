#include "app_status.h"
#include "kernel/iso_image.hpp"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <string_view>
#include <string>
#include <vector>

#include "app_config.h"
#include "app_memory.h"
#include "app_stdio_lock.h"
#include "app_ui.h"
#include "platform.h"
#include "progress_beat.h"
#include "vita_rend_arena.h"
#include "app_prof.h"

#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/exec.hpp"
#include "psprecomp/runtime.hpp"
#include "audio/audio_sink.hpp"
#include "gpu/ge_worker.hpp"
#include "gpu/gl/gl_platform.h"
#include "gpu/gl/gl_renderer.hpp"
#include "gpu/split_renderer.hpp"
#include "settings/port_settings.hpp"
#include "infected_bot.hpp"
#include "infected_tuning.hpp"
#if defined(INFECTED_AOT_ONLY)
#include "infected_native.hpp"
#endif
#include "hle/hle_common.hpp"
#include "kernel/kernel.hpp"
#include "kernel/iso_image.hpp"
#include "perf/bringup_stats.hpp"
#include "perf/frame_stats.hpp"
#include "perf/phase_timers.hpp"

extern psprecomp::AllegrexContext g_cpu;   // exec.cpp: the one live register file (read racily for the watchdog's report)

namespace app::status {
namespace {

using namespace portablekit;

uint32_t g_cpu_pc() { return g_cpu.pc; }

struct Snap {
    uint64_t t_us = 0;
    uint64_t flips = 0;
    uint32_t us[phase::kCount] = {};
    uint32_t calls[phase::kCount] = {};
    uint64_t switches = 0;
    uint64_t underruns = 0;
    uint64_t gl_draws = 0;
    uint64_t submits = 0;
    uint64_t presented = 0;
    uint64_t lean_calls = 0, interp_calls = 0, hle_calls = 0;
    portablekit::IsoCacheStats io;   // the disc read cache (all zero without it)
    bool io_on = false;
    plat::PaceStats pace;
};

Snap g_last;
std::atomic<psprecomp::Runtime*> g_rt{nullptr};
struct CallSite {
    std::string library;
    uint32_t nid = 0;
    uint32_t ra = 0;
    uint64_t count = 0;
};
std::map<std::pair<uint32_t, uint32_t>, CallSite> g_sites;   // (nid, ra) -> count; library kept for the name lookup

uint32_t g_trace_left = 0;       // trace_hle=N: the first N HLE calls, one line each, in call order (thread, import, a0..a3)
int g_hle_top = 0;               // cached once from config.txt hle_top=N (never look up std::map/getenv per HLE call!)

// The watchdog's view of the guest: the last HLE import it called (the stall is usually inside or right after one).
std::atomic<uint32_t> g_last_nid{0};
std::atomic<const char*> g_last_library{nullptr};
std::atomic<uint32_t> g_import_calls{0};
std::atomic<uint64_t> g_last_presented{0};
std::atomic<bool> g_wd_stop{false};
plat::Thread* g_wd_thread = nullptr;

void on_import(psprecomp::Runtime& rt, std::string_view library, uint32_t nid, psprecomp::AllegrexContext& ctx) {
    g_last_nid.store(nid, std::memory_order_relaxed);
    g_last_library.store(library.data(), std::memory_order_relaxed);   // names live in the registry for the whole run
    g_import_calls.store(g_import_calls.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);   // single writer (Core 0)
    if (g_trace_left) {
        g_trace_left--;
        const auto name = rt.nids().resolve(std::string(library), nid);
        portablekit::Thread* t = portablekit::kernel().current_thread();
        uint32_t lo = 0, hi = 0;
        if (name && *name == "sceKernelSysClock2USec") {   // the 64-bit clock value the game is about to convert
            lo = rt.memory().load32(ctx.gpr[4]);
            hi = rt.memory().load32(ctx.gpr[4] + 4);
        }
        plat::logf("[call] %-18s %s %08X %08X %08X %08X%s", t ? t->name.c_str() : "?", name ? name->c_str() : "?", ctx.gpr[4], ctx.gpr[5], ctx.gpr[6], ctx.gpr[7],
                   (name && *name == "sceKernelSysClock2USec") ? (std::string(" clock=") + std::to_string(((uint64_t)hi << 32) | lo)).c_str() : "");
    }
    if (g_hle_top <= 0) return;
    const uint32_t ra = ctx.gpr[31];
    CallSite& c = g_sites[{nid, ra}];
    if (c.count++ == 0) {
        c.library = std::string(library);
        c.nid = nid;
        c.ra = ra;
    }
}
bool g_installed = false;
uint64_t g_minute_mark = 0;

Snap take() {
    Snap s;
    s.t_us = plat::now_us();
    s.flips = bringup::flip_count();
    for (unsigned i = 0; i < phase::kCount; i++) {
        s.us[i] = phase::total_us((phase::Phase)i);
        s.calls[i] = phase::total_calls((phase::Phase)i);
    }
    const psprecomp::ExecStats e = psprecomp::exec_stats();
    s.lean_calls = e.lean_calls;
    s.interp_calls = e.interpreted_calls;
    s.hle_calls = e.hle_calls;
    s.switches = kernel().switch_count();
    s.io_on = portablekit::iso_cache_stats(s.io);
    plat::gl_pace_stats(&s.pace);
    // gaps of the pump (the device found nothing) and of the sink (producers behind the device while audio was playing)
    s.underruns = (plat::audio_is_open() ? plat::audio_stats().underruns : 0) + portablekit::audio::AudioSink::instance().telemetry().underruns;
    if (gpu::Renderer* r = media_renderer()) {
        s.presented = r->frames_presented();
        g_last_presented.store(s.presented, std::memory_order_relaxed);
        s.submits = r->draws_submitted();
#if !defined(INFECTED_NO_GL)
        // total_stats() only takes in a frame's counters when reset_frame_stats() is called (the replay tools do; the game does not): add the open frame.
        const gpu::GlRenderer* gl = static_cast<gpu::GlRenderer*>(gpu::innermost(r));
        s.gl_draws = gl->total_stats().gl_draws + gl->frame_stats().gl_draws;
#endif
    }
    return s;
}

// ------------------------------------------------------------------------------------------------------------ bench=play
// The report of bench=play (app_bench.h): the bot plays a mission with the normal threaded renderer and every `every_s` seconds, and once more
// at the end, one [play] line says how the device did. Frame times come from the flips themselves (tuning's flip observer, on the guest thread).
struct Metrics {
    double frame_ms = 0, guest_ms = 0, ge_pct = 0, present_ms = 0;
    unsigned draws_pf = 0, gl_pf = 0;
};

Metrics metrics_between(const Snap& a, const Snap& b, bool threaded) {
    Metrics m;
    const uint64_t df = b.flips - a.flips;
    const double dt = (b.t_us - a.t_us) / 1e6;
    if (df == 0 || dt <= 0.0) return m;
    const double frames = (double)df;
    double ms[phase::kCount];
    for (unsigned i = 0; i < phase::kCount; i++) ms[i] = (uint32_t)(b.us[i] - a.us[i]) / 1000.0 / frames;
    portablekit::gpu::SplitRenderer* split = portablekit::gpu::split_of(media_renderer());
    const bool split_on = split != nullptr && split->forwarding();
    const double gewalk = split_on ? ms[phase::GeWalk] : ms[phase::GeWalk] - ms[phase::GlSubmit];
    const double hle_excl = ms[phase::Hle] - ms[phase::GeWalk] - ms[phase::Present] - ms[phase::Decode] - ms[phase::Audio] - ms[phase::IsoRead];
    const double accounted = (threaded ? 0.0 : (gewalk > 0 ? gewalk : 0) + ms[phase::GlSubmit] + ms[phase::Present]) + (hle_excl > 0 ? hle_excl : 0) + ms[phase::Decode] +
                             ms[phase::Audio] + ms[phase::IsoRead] + ms[phase::Idle];
    m.frame_ms = dt * 1000.0 / frames;
    m.guest_ms = std::max(0.0, m.frame_ms - accounted);
    m.present_ms = ms[phase::Present];
    // The busier of the GE side's threads: one GE thread (GeWalk contains GlSubmit), or with the split the walker or the GL thread.
    const double walker_busy = std::max(0.0, m.frame_ms - ms[phase::WalkIdle] - (split_on ? ms[phase::SplitWait] : 0.0));
    const double ge_side = split_on ? std::max(walker_busy, m.frame_ms - ms[phase::GlIdle]) : (threaded ? walker_busy : ms[phase::GeWalk] + ms[phase::Present]);
    m.ge_pct = m.frame_ms > 0 ? 100.0 * ge_side / m.frame_ms : 0.0;
    m.draws_pf = (unsigned)((b.submits - a.submits) / df);
    m.gl_pf = (unsigned)((b.gl_draws - a.gl_draws) / df);
    return m;
}

struct Play {
    bool on = false, began = false, finished = false;
    long max_s = 300, every_s = 10;
    uint64_t begin_us = 0, win_us = 0, last_flip_us = 0;
    uint64_t begin_flip = 0;
    Snap win, all;
    std::vector<uint32_t> dt_win, dt_all;           // microseconds between two flips
    struct Alive {
        uint64_t sum = 0, n = 0;
        unsigned max = 0;
    } aw, aa;                                       // enemies alive: this window, the whole run
    unsigned lines = 0;
};
Play g_play;

// fps over a set of frame intervals: average, and the average rate of the slowest 1 % of the frames ("1 % low").
void fps_of(const std::vector<uint32_t>& dts, double* avg, double* low1) {
    *avg = *low1 = 0.0;
    if (dts.empty()) return;
    uint64_t sum = 0;
    for (uint32_t d : dts) sum += d;
    if (sum == 0) return;
    *avg = 1e6 * (double)dts.size() / (double)sum;
    std::vector<uint32_t> sorted(dts);
    const size_t worst = std::max<size_t>(1, sorted.size() / 100);
    std::nth_element(sorted.begin(), sorted.begin() + (sorted.size() - worst), sorted.end());
    uint64_t wsum = 0;
    for (size_t i = sorted.size() - worst; i < sorted.size(); i++) wsum += sorted[i];
    *low1 = wsum ? 1e6 * (double)worst / (double)wsum : 0.0;
}

// "defaults", or the settings that differ from the defaults (a developer override in config.txt counts), plus the pack the renderer really uses.
std::string settings_text() {
    namespace port = portablekit::port;
    std::string text;
    for (size_t i = 0; i < port::kKeyCount; i++) {
        const port::Key key = (port::Key)i;
        if (port::settings().is_default(key)) continue;
        text += std::string(text.empty() ? "" : " ") + port::info(key).name + "=" + port::settings().value(key);
    }
    if (text.empty()) text = "all defaults";
    const char* pack = "off";
#if !defined(INFECTED_NO_GL)
    if (gpu::Renderer* r = media_renderer()) {
        const gpu::HdMode mode = static_cast<gpu::GlRenderer*>(gpu::innermost(r))->hd_mode();
        pack = mode == gpu::HdMode::X2 ? "2x" : (mode == gpu::HdMode::X4 ? "4x" : "off");
    }
#endif
    return std::string("HD pack in use=") + pack + "; settings: " + text;
}

void play_line(const char* tag, const Snap& from, const Snap& to, const std::vector<uint32_t>& dts, uint64_t shown_us, const Play::Alive& al) {
    const bool threaded = portablekit::gpu::ge_worker().active();
    const Metrics m = metrics_between(from, to, threaded);
    double avg = 0, low1 = 0;
    fps_of(dts, &avg, &low1);
    const infected::bot::Status st = infected::bot::status();
    const double alive_avg = al.n ? (double)al.sum / (double)al.n : 0.0;
    plat::logf("[play] %s%4.0fs flips=%u fps=%.1f low1%%=%.1f | guest=%.1fms ge=%.0f%% swap=%.1fms | draws/f=%u | infected=%u(avg %.1f max %u) deaths=%u | %s", tag,
               shown_us / 1e6, (unsigned)dts.size(), avg, low1, m.guest_ms, m.ge_pct, m.present_ms, m.draws_pf, st.infected_alive, alive_avg, al.max, st.deaths,
               settings_text().c_str());
    plat::log_flush();
}

void on_flip(uint64_t flip) {
    Play& p = g_play;
    if (!p.on || p.finished) return;
    const uint64_t now = plat::now_us();
    const infected::bot::Status st = infected::bot::status();
    if (!p.began) {
        if (!st.playing) return;
        p.began = true;
        p.begin_us = p.win_us = p.last_flip_us = now;
        p.begin_flip = flip;
        p.win = p.all = take();
        plat::logf("[play] begin at flip %llu: a mission is running, the bot plays; a line every %lds, the run ends %lds after this point or when the mission is over",
                   (unsigned long long)flip, p.every_s, p.max_s);
        plat::logf("[play] %s", settings_text().c_str());
        return;
    }
    const uint32_t dt = (uint32_t)std::min<uint64_t>(now - p.last_flip_us, 0xFFFFFFFFu);
    p.last_flip_us = now;
    p.dt_win.push_back(dt);
    if (p.dt_all.size() < 2000000) p.dt_all.push_back(dt);
    for (Play::Alive* a : {&p.aw, &p.aa}) {
        a->sum += st.infected_alive;
        a->n++;
        a->max = std::max(a->max, st.infected_alive);
    }
    const bool over = st.results || now - p.begin_us >= (uint64_t)p.max_s * 1000000ull;
    if (now - p.win_us >= (uint64_t)p.every_s * 1000000ull && !over) {
        const Snap t = take();
        play_line("t=", p.win, t, p.dt_win, now - p.begin_us, p.aw);  // the window is every_s long, the label is the time since the mission began
        p.lines++;
        p.win = t;
        p.win_us = now;
        p.dt_win.clear();
        p.aw = Play::Alive();
    }
    if (over) {
        p.finished = true;
        const Snap t = take();
        if (!p.dt_win.empty()) play_line("last t=", p.win, t, p.dt_win, now - p.begin_us, p.aw);
        play_line("FINAL ", p.all, t, p.dt_all, now - p.begin_us, p.aa);
        plat::logf("[play] end: %s after %.0f s of play (%llu flips), mission %s, bot deaths %u. %s", st.results ? "the mission is over" : "time limit",
                   (now - p.begin_us) / 1e6, (unsigned long long)(flip - p.begin_flip), st.missions_completed ? "COMPLETED" : "not completed", st.deaths,
                   app::memory_line().c_str());
        plat::log_flush();
        if (auto* rt = g_rt.load(std::memory_order_acquire)) rt->stop("bench complete (play)");
    }
}

}  // namespace

void play_enable(long max_seconds, long every_seconds) {
    g_play.on = true;
    g_play.max_s = max_seconds > 0 ? max_seconds : 300;
    g_play.every_s = every_seconds > 0 ? every_seconds : 10;
    infected::set_flip_observer(&on_flip);
}

void report(const char* why) {
    const Snap now = take();
    const double dt = (now.t_us - g_last.t_us) / 1e6;
    if (dt <= 0.0) return;
    const uint64_t df = now.flips - g_last.flips;
    const double frames = df ? (double)df : 1.0;
    double ms[phase::kCount];
    double accounted = 0.0;
    for (unsigned i = 0; i < phase::kCount; i++) {
        ms[i] = (uint32_t)(now.us[i] - g_last.us[i]) / 1000.0 / frames;
    }
    // GeWalk contains GlSubmit. The leaves (decode, audio mix, disc reads, the display lists, the flip) run inside HLE calls, so the
    // timed HLE total (stats_hle=1) has them in it; hle= below is what is left of it.
    // With the split GE thread (config.txt ge_split=1) GlSubmit is the GL thread's, not part of the walker's GeWalk.
    portablekit::gpu::SplitRenderer* split = portablekit::gpu::split_of(media_renderer());
    const bool split_on = split != nullptr && split->forwarding();
    const double gewalk = split_on ? ms[phase::GeWalk] : ms[phase::GeWalk] - ms[phase::GlSubmit];
    const double hle_excl = ms[phase::Hle] - ms[phase::GeWalk] - ms[phase::Present] - ms[phase::Decode] - ms[phase::Audio] - ms[phase::IsoRead];
    // With the GE thread (core 1) the list walk, the GL submission and the present run beside the guest, not inside its frame: they are
    // not subtracted from it, and "ge=" is the share of the frame the GE thread was busy (above 100 % the GE thread is the bottleneck).
    static bool threaded_seen = false;   // the last report comes after the worker has stopped
    if (portablekit::gpu::ge_worker().active()) threaded_seen = true;
    const bool threaded = threaded_seen;
    accounted = (threaded ? 0.0 : (gewalk > 0 ? gewalk : 0) + ms[phase::GlSubmit] + ms[phase::Present]) + (hle_excl > 0 ? hle_excl : 0) +
                ms[phase::Decode] + ms[phase::Audio] + ms[phase::IsoRead] + ms[phase::Idle];
    const double frame_ms = df ? dt * 1000.0 / df : 0.0;
    const double guest = frame_ms - accounted;
    const unsigned draws_pf = df ? (unsigned)((now.submits - g_last.submits) / df) : 0;
    const unsigned gl_pf = df ? (unsigned)((now.gl_draws - g_last.gl_draws) / df) : 0;
    // The GE side's threads are busy whenever they are not asleep waiting for a job (WalkIdle, GlIdle) or, the walker, for the GL
    // thread (SplitWait): exact, and two clock reads a sleep instead of two a draw.
    const double walker_busy_ms = std::max(0.0, frame_ms - ms[phase::WalkIdle] - (split_on ? ms[phase::SplitWait] : 0.0));
    const double gl_busy_ms = std::max(0.0, frame_ms - ms[phase::GlIdle]);
    const double ge_busy_ms = walker_busy_ms;
    char ge_label[48];
    if (split_on) snprintf(ge_label, sizeof(ge_label), "split:walk %.0f%% gl ", frame_ms > 0 ? 100.0 * walker_busy_ms / frame_ms : 0.0);
    else snprintf(ge_label, sizeof(ge_label), "%s", threaded ? "thr:" : "inline:");
    const auto snd = portablekit::audio::AudioSink::instance().telemetry();
    // Frame skipping: frames left undrawn so far, how far behind the walker the GL thread runs, and whether the guest runs ahead of it.
    const portablekit::gpu::FrameSkipStats fs = split_on ? split->frame_skip_stats() : portablekit::gpu::FrameSkipStats{};
    char line[1300];
    snprintf(line, sizeof(line),
             "[stat] %s t=%.0fs flips=%llu(+%llu) presented=%llu(+%llu) frame=%.1fms ge=%s%.0f%% | ms/frame guest=%.1f hle=%s gewalk=%.1f (vertex=%.1f) glsubmit=%.1f present=%.1f "
             "decode=%.1f decode_bg=%.1f audio=%.1f io=%.1f idle=%.1f (gesync=%.1f flipwait=%.1f) | splitwait=%.1f walkidle=%.1f glidle=%.1f | draws/f=%u gl_draws/f=%u | switches/s=%.0f calls/f lean=%.0f interp=%.0f hle=%.0f | audio q=%u underruns=%llu(+%llu) snd fill=%llu silent=%llu lost=%llu rst=%llu over=%llu lead=%lld ppm=%d | skip=%llu catchup=%d lag=%.1fms",
             why, now.t_us / 1e6, (unsigned long long)now.flips, (unsigned long long)df, (unsigned long long)now.presented,
             (unsigned long long)(now.presented - g_last.presented), frame_ms, ge_label,
             frame_ms > 0 ? 100.0 * (split_on ? gl_busy_ms : ge_busy_ms) / frame_ms : 0.0, guest < 0 ? 0.0 : guest,
             cfg_bool("stats_hle", false) ? "on" : "off", gewalk < 0 ? 0.0 : gewalk, ms[phase::GeVertex], ms[phase::GlSubmit], ms[phase::Present],
             ms[phase::Decode], ms[phase::DecodeBg],   // decode= is the game thread's; decode_bg= is decoded ahead on another core
             ms[phase::Audio], ms[phase::IsoRead], ms[phase::Idle], ms[phase::GeSync], ms[phase::FlipWait], ms[phase::SplitWait], ms[phase::WalkIdle], ms[phase::GlIdle], draws_pf, gl_pf, (now.switches - g_last.switches) / dt,
             (now.lean_calls - g_last.lean_calls) / frames, (now.interp_calls - g_last.interp_calls) / frames, (now.hle_calls - g_last.hle_calls) / frames,
             plat::audio_is_open() ? (unsigned)plat::audio_queued_frames() : 0u, (unsigned long long)now.underruns,
             (unsigned long long)(now.underruns - g_last.underruns),
             (unsigned long long)snd.fill, (unsigned long long)snd.silent, (unsigned long long)snd.dropped, (unsigned long long)snd.restarts,
             (unsigned long long)plat::audio_stats().overruns, (long long)snd.lead, (int)plat::audio_stats().rate_ppm,
             (unsigned long long)fs.skipped_frames, fs.catchup ? 1 : 0, fs.lag_us / 1000.0);
    {
        // The disc read cache, this second: blocks found (hit), read by the game thread (miss), found being read by the worker (wait), read ahead
        // by the worker (pf); "io=" above is the time the game thread spent in disc reads. Present pacing: presents this second that came
        // 1, 2, 3 or 4+ vblanks after the one before (pace=1/2/3/4+), and the swap interval in use (lock=2 is present_vblank_lock).
        const size_t used = strlen(line);
        if (now.io_on)
            snprintf(line + used, sizeof(line) - used, " | ioc=hit %llu miss %llu wait %llu pf %llu err %llu", (unsigned long long)(now.io.hits - g_last.io.hits),
                     (unsigned long long)(now.io.misses - g_last.io.misses), (unsigned long long)(now.io.waits - g_last.io.waits),
                     (unsigned long long)(now.io.prefetched - g_last.io.prefetched), (unsigned long long)(now.io.errors - g_last.io.errors));
        const size_t more = strlen(line);
        snprintf(line + more, sizeof(line) - more, " | pace=%llu/%llu/%llu/%llu lock=%d", (unsigned long long)(now.pace.v1 - g_last.pace.v1),
                 (unsigned long long)(now.pace.v2 - g_last.pace.v2), (unsigned long long)(now.pace.v3 - g_last.pace.v3),
                 (unsigned long long)(now.pace.v4 - g_last.pace.v4), now.pace.interval);
    }
#if !defined(INFECTED_NO_GL)
    // Anti-aliasing Auto: whether FXAA is on now, and how often it has gone off and come back since the start (log lines: "[aa] auto: ...").
    if (gpu::Renderer* r = media_renderer()) {
        const portablekit::gpu::GlRenderer::AutoAaInfo aa = static_cast<portablekit::gpu::GlRenderer*>(portablekit::gpu::innermost(r))->auto_aa_info();
        const size_t used = strlen(line);
        if (aa.state >= 0) snprintf(line + used, sizeof(line) - used, " | aa=auto:%s(off %u, on %u)", aa.state ? "on" : "off", aa.offs, aa.ons);
        // The last rung of Auto: the 3D picture at the smaller scale now (ss=85) or at full size (ss=100); absent when the rung is not in use.
        if (aa.scaled >= 0) {
            const size_t more = strlen(line);
            snprintf(line + more, sizeof(line) - more, " | ss=%s(down %u, up %u, %llu frames)", aa.scaled ? "scaled" : "full", aa.scale_downs, aa.scale_ups,
                     (unsigned long long)aa.scaled_frames);
        }
    }
#endif
    // with the HLE timer on, replace the on/off marker by the number
    if (cfg_bool("stats_hle", false)) {
        char* p = strstr(line, "hle=on");
        if (p) {
            char num[16];
            snprintf(num, sizeof(num), "%.1f", hle_excl > 0 ? hle_excl : 0.0);
            std::string rest = p + 6;
            std::string head(line, p - line);
            snprintf(line, sizeof(line), "%shle=%s%s", head.c_str(), num, rest.c_str());
        }
    }
#if !defined(INFECTED_NO_GL)
    // vitaGL's own counters (patches 0005-0007), totals since the start: one more line a second.
    {
        portablekit::gpu::glp::VitaglStats v;
        if (portablekit::gpu::glp::vitagl_stats(v, false)) {
            plat::logf("[vgl] scenes display=%u fbo=%u begin_ms=%.1f (max %.1f) retries=%u failed=%u | mask quads begin=%u scissor=%u skipped=%u | depth made=%u loads=%u trimmed=%u | "
                       "shaders cache=%u compiled=%u failed=%u | alloc_fail=%u gc_pauses=%u (%.1f ms, max %.1f)",
                       v.scene_begins_display, v.scene_begins_fbo, v.scene_begin_us / 1000.0, v.scene_begin_us_max / 1000.0, v.scene_begin_retries, v.scene_begin_failures,
                       v.mask_quads_begin, v.mask_quads_scissor, v.mask_quads_skipped, v.depth_buffers_made, v.depth_loads, v.depth_loads_trimmed,
                       v.shader_cache_hits, v.shader_compiles, v.shader_compile_failures, v.alloc_failures, v.gc_pauses, v.gc_pause_us / 1000.0, v.gc_pause_us_max / 1000.0);
        }
    }
#endif
    plat::logf("%s", line);
    {
        // The stability counters of this build, one line a second: audio underruns (faded, and the cushion that grew after them),
        // the audio port reopened after sleep, the log queue, the stdio lock, disc reopens, power ticks, suspends and core 3.
        const plat::AudioStats as = plat::audio_is_open() ? plat::audio_stats() : plat::AudioStats();
        const plat::LogStats ls = plat::log_stats();
        const app::StdioLockStats sl = app::stdio_lock_stats();
        const plat::PowerStats ps = plat::power_stats();
        const plat::Core3Stats c3 = plat::core3_stats();
        plat::logf("[stab] audio underruns=%llu(%llu frames) cushion=%llu fades=%u pump_late=%u port_reopens=%u(fail %u) | log %s queued=%llu dropped=%llu maxq=%u | "
                   "stdio locked=%llu opens=%llu wait<=%uus openhold<=%uus timeouts=%u | iso reopens=%llu(fail %llu) | power ticks=%llu suspends=%u resumes=%u clock_after=%dMHz | core3 tries=%d late=%u moved=%u",
                   (unsigned long long)snd.underruns, (unsigned long long)snd.underrun_frames, (unsigned long long)snd.cushion, as.fades, as.late_periods,
                   as.port_reopens, as.port_reopen_failures, ls.async ? "async" : "sync", (unsigned long long)ls.queued, (unsigned long long)ls.dropped,
                   ls.max_depth, (unsigned long long)sl.locked_calls, (unsigned long long)sl.open_calls, sl.max_wait_us, sl.max_hold_open_us, sl.lock_timeouts,
                   (unsigned long long)portablekit::IsoImage::reopen_total(), (unsigned long long)portablekit::IsoImage::reopen_failed_total(),
                   (unsigned long long)plat::power_tick_count(), ps.suspends, ps.resumes, ps.mhz_after_resume, c3.probe_tries, c3.late_periods, c3.threads_moved);
        InfectedArenaStats arena{};
        infected_rend_arena_stats(&arena);
        uint32_t s6[6] = {};
        const bool have_stream = plat::gl_stream_stats(s6);
        if (arena.enabled || have_stream) {
            plat::logf("[mem-fast] arena(%s) w=%lu(fb=%lu,pk=%luK) d=%lu(fb=%lu,pk=%luK) gl=%lu(fb=%lu,pk=%luK) rem=%lu | stream(%s) peak=%uK/%uK ovr=%u flushes=%u (%uK)",
                       arena.enabled ? "on" : "off",
                       (unsigned long)arena.walker_allocs, (unsigned long)arena.walker_fallbacks, (unsigned long)(arena.walker_peak_bytes >> 10),
                       (unsigned long)arena.decode_allocs, (unsigned long)arena.decode_fallbacks, (unsigned long)(arena.decode_peak_bytes >> 10),
                       (unsigned long)arena.gl_allocs, (unsigned long)arena.gl_fallbacks, (unsigned long)(arena.gl_peak_bytes >> 10),
                       (unsigned long)(arena.walker_remote_frees + arena.decode_remote_frees + arena.gl_remote_frees),
                       have_stream ? "on" : "off",
                       (unsigned)(s6[2] >> 10), (unsigned)(s6[0] >> 10),
                       (unsigned)s6[3], (unsigned)s6[4], (unsigned)(s6[5] >> 10));
        }
    }
    {
        // Every tenth report: the native loops (port/host/infected_native.cpp), calls run natively / left to the original code,
        // and the game's per-frame delays not slept because the frame was late (GameProfile::late_frame_delay_return).
        static uint32_t native_ticks = 0;
        if (native_ticks++ % 10u == 0u || (why && strcmp(why, "final") == 0)) {
#if defined(INFECTED_AOT_ONLY)
            const std::string native = infected::native::stats();
#else
            const std::string native;
#endif
            plat::logf("[native] handled/original: %s | late delays skipped=%u (%.1f ms)", native.empty() ? "none installed" : native.c_str(),
                       (unsigned)kernel().late_delays_skipped(), kernel().late_delay_us() / 1000.0);
        }
    }
    static uint32_t flush_ticks = 0;
    if (why && strcmp(why, "final") == 0) {
        plat::log_flush();
    } else if (++flush_ticks >= 10u) {
        flush_ticks = 0u;
        plat::log_request_flush();   // asynchronous flush on the log writer thread every 10 s: never stall Core 0 on SD card I/O
    }

    // hle_top=N: the N most called HLE imports of the last second, each with the return address of its most frequent call site.
    if (psprecomp::Runtime* rt = g_rt.load(std::memory_order_acquire); rt != nullptr && g_hle_top > 0) {
        const size_t top = (size_t)g_hle_top;
        std::vector<std::pair<uint64_t, const CallSite*>> order;
        for (const auto& e : g_sites) order.emplace_back(e.second.count, &e.second);
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string out;
        for (size_t i = 0; i < order.size() && i < top; i++) {
            const CallSite& c = *order[i].second;
            const auto name = rt->nids().resolve(c.library, c.nid);
            char one[200];
            snprintf(one, sizeof(one), " %s@%08X=%llu", name ? name->c_str() : "?", c.ra, (unsigned long long)c.count);
            out += one;
        }
        g_sites.clear();
        plat::logf("[hle]%s", out.empty() ? " (no imports this second)" : out.c_str());
    }

    // dump_threads=N: the kernel's thread table (state, what each waits for, pc) every N seconds.
    {
        static uint64_t next_dump_us = 0;
        const int every = (int)cfg_int("dump_threads", 0);
        if (every > 0 && now.t_us >= next_dump_us) {
            next_dump_us = now.t_us + (uint64_t)every * 1000000ull;
            const std::string text = kernel().describe_threads();
            size_t pos = 0;
            while (pos <= text.size()) {
                size_t eol = text.find('\n', pos);
                if (eol == std::string::npos) eol = text.size();
                plat::logf("[threads] %.*s", (int)(eol - pos), text.c_str() + pos);
                pos = eol + 1;
            }
        }
    }

    const bool hud_on = cfg_bool("hud", false);
    ui::hud_enable(hud_on);
    if (hud_on) {
        char h1[160], h2[160];
        snprintf(h1, sizeof(h1), "%.1ffps %lluf %.1fms g%.1f ge%.1f gl%.1f p%.1f", df / dt, (unsigned long long)now.flips, frame_ms,
                 guest < 0 ? 0.0 : guest, gewalk < 0 ? 0.0 : gewalk, ms[phase::GlSubmit], ms[phase::Present]);
        plat::MemInfo m;
        plat::mem_info(&m);
        snprintf(h2, sizeof(h2), "d%u/%u sw%.0f user%dM cdram%dM heap%uM", draws_pf, gl_pf, (now.switches - g_last.switches) / dt,
                 (int)(m.user_free >> 20), (int)(m.cdram_free >> 20), (unsigned)(m.malloc_arena >> 20));
        ui::hud_set(h1, h2);
    }

    if (now.t_us - g_minute_mark >= 60ull * 1000000ull) {
        g_minute_mark = now.t_us;
        plat::logf("[stat] %s", app::memory_line().c_str());
    }
    g_last = now;
}

// The watchdog (config.txt: watchdog=8 seconds without a presentation, freeze_secs=10 seconds without ANY progress, freeze_dump=0
// opt-in, watchdog_core=2). It reads only; the stall itself is not touched. Three things it does:
//   1. START+SELECT+L+R held for 3 s ends the process (a game that no longer reads the pad).
//   2. "[watchdog] no presentation ..." in the log, as before (the log is written by the plat-log thread, so it needs that thread).
//   3. When nothing at all moves for freeze_secs (no flip, no presentation, no guest import call, no
//      GL swap, no hardware movie decode) it writes a snapshot straight to ux0:data/infected/freeze.txt with plain sceIo calls
//      and sceIoSyncByFd, bypassing the log queue and its writer thread: the table of every platform thread (state, what it
//      waits on, the core it ran on, CPU time used and how much of it in the last 100 ms), the last checkpoint ("beat") of the
//      log writer, the audio pump, the GL swap and the hardware decoder with its age, the counters and the guest's own
//      view. When freeze_dump > 0 (opt-in diagnostic, e.g. 60) it faults on purpose after that many seconds so the console
//      writes a psp2core dump with every thread's PC, LR and stack.
// It runs on core 2 and above the helpers' priority: it used to sit on core 3 below everything, i.e. on the core and at the rank
// where a stall of the helper core silenced it together with the log writer.
constexpr size_t kSnapBytes = 24 * 1024;
char g_snap[kSnapBytes];   // only the watchdog thread writes it (a 64 KiB stack is not the place for 24 KiB)
size_t g_snap_len = 0;

void snap_add(const char* fmt, ...) PLAT_PRINTF(1, 2);
void snap_add(const char* fmt, ...) {
    if (g_snap_len + 1 >= kSnapBytes) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(g_snap + g_snap_len, kSnapBytes - g_snap_len, fmt, ap);
    va_end(ap);
    if (n > 0) g_snap_len = std::min(kSnapBytes - 1, g_snap_len + (size_t)n);
}

const char* thread_status_name(int s) {
    switch (s) {
        case 1: return "RUNNING";
        case 2: return "READY";
        case 4: return "STANDBY";
        case 8: return "WAITING";
        case 16: return "DORMANT";
        case 32: return "DEAD";
        default: return s < 0 ? "gone" : "?";
    }
}

struct Progress {
    uint64_t flips = 0, presented = 0, swaps = 0, movie_hw = 0;
    uint32_t imports = 0;
    bool operator==(const Progress& o) const {
        return flips == o.flips && presented == o.presented && imports == o.imports && swaps == o.swaps && movie_hw == o.movie_hw;
    }
};

Progress read_progress() {
    Progress p;
    p.flips = bringup::flip_count();
    p.presented = g_last_presented.load(std::memory_order_relaxed);
    p.imports = g_import_calls.load(std::memory_order_relaxed);
    p.swaps = plat::g_beats[plat::kBeatGlSwap].n.load(std::memory_order_relaxed);
    p.movie_hw = plat::g_beats[plat::kBeatMovieHw].n.load(std::memory_order_relaxed);
    return p;
}

void freeze_path(char* out, size_t n) {
    const char* lp = plat::log_path();
    snprintf(out, n, "%s", lp && lp[0] ? lp : "ux0:data/infected/log.txt");
    char* slash = strrchr(out, '/');
    if (slash) *(slash + 1) = 0;
    else out[0] = 0;
    strncat(out, "freeze.txt", n - strlen(out) - 1);
}

// Stage 1 (platform threads, beats, counters: nothing in it can wait for a lock the game holds) is on the card, synced, before stage 2
// (the guest's thread table, which allocates and so could wait for a lock a stuck thread holds) is tried.
void write_freeze_snapshot(const char* why, uint64_t stalled_us, int event_no, const Progress& p) {
    char path[300];
    freeze_path(path, sizeof(path));
    const uint64_t now = plat::now_us();
    g_snap_len = 0;
    snap_add("=== freeze snapshot #%d at process time %.3f s: %s (nothing moved for %.1f s)\n", event_no, now / 1e6, why, stalled_us / 1e6);
    snap_add("counters: flips=%llu presented=%llu guest_imports=%u gl_swaps=%llu movie_hw_calls=%llu power_ticks=%llu\n",
             (unsigned long long)p.flips, (unsigned long long)p.presented, (unsigned)p.imports, (unsigned long long)p.swaps,
             (unsigned long long)p.movie_hw, (unsigned long long)plat::power_tick_count());
    {
        const plat::LogStats ls = plat::log_stats();
        snap_add("log: async=%d queued=%llu dropped=%llu max_depth=%u (a writer that is stuck in sceIoWrite shows as beat log-writer 'io-write' below)\n",
                 ls.async ? 1 : 0, (unsigned long long)ls.queued, (unsigned long long)ls.dropped, ls.max_depth);
    }
    for (int i = 0; i < plat::kBeatCount; i++) {
        const plat::BeatSlot& b = plat::g_beats[i];
        const uint64_t t = b.t_us.load(std::memory_order_relaxed);
        const char* what = b.what.load(std::memory_order_relaxed);
        snap_add("beat %-10s n=%llu last='%s' %s%.3f s ago\n", plat::beat_name(i), (unsigned long long)b.n.load(std::memory_order_relaxed),
                 what ? what : "-", t ? "" : "never, ", t ? (now - t) / 1e6 : 0.0);
    }
    plat::ThreadSnap a[40], b[40];
    const int na = plat::thread_snapshot(a, 40);
    plat::sleep_us(100000);
    const int nb = plat::thread_snapshot(b, 40);
    snap_add("threads (state now; run_us = CPU time used so far, +d = used in the 100 ms between two samples):\n");
    int ready_idle_c3 = 0, c3 = 0;
    for (int i = 0; i < nb; i++) {
        const plat::ThreadSnap& t = b[i];
        const uint64_t before = i < na && a[i].id == t.id ? a[i].run_us : t.run_us;
        const uint64_t d = t.run_us - before;
        snap_add("  id=0x%08X %-16s core=%d prio=%d %-8s wait_type=0x%X wait_id=0x%X cpu=%d run_us=%llu (+%llu)\n", (unsigned)t.id, t.name, t.core,
                 t.prio, thread_status_name(t.status), t.wait_type, (unsigned)t.wait_id, t.cpu, (unsigned long long)t.run_us, (unsigned long long)d);
        if (t.core == 3 && t.status > 0) {
            c3++;
            if (t.status == 2 && d == 0) ready_idle_c3++;
        }
    }
    if (c3 > 0 && ready_idle_c3 > 0)
        snap_add("verdict hint: %d of %d live core-3 helper threads are READY yet used no CPU in 100 ms: the helper core is not running them\n", ready_idle_c3, c3);
    plat::file_write_sync(path, g_snap, g_snap_len, event_no > 1);

    // Stage 2: the guest's view.
    g_snap_len = 0;
    const char* lib = g_last_library.load(std::memory_order_relaxed);
    std::string name = "?";
    if (psprecomp::Runtime* rt = g_rt.load(std::memory_order_acquire); rt && lib) {
        const auto n = rt->nids().resolve(std::string(lib), g_last_nid.load(std::memory_order_relaxed));
        if (n) name = *n;
    }
    snap_add("guest: last HLE import %s | guest pc 0x%08X | gl %s\n", name.c_str(), g_cpu_pc(), plat::gl_is_ready() ? "up" : "down");
    plat::file_write_sync(path, g_snap, g_snap_len, true);
    if (stalled_us >= 10000000ull && g_import_calls.load(std::memory_order_relaxed) == p.imports) {
        g_snap_len = 0;
        const std::string text = kernel().describe_threads();
        snap_add("guest threads:\n%.*s\n", (int)std::min<size_t>(text.size(), 8 * 1024), text.c_str());
        plat::file_write_sync(path, g_snap, g_snap_len, true);
    }
    plat::logf("[watchdog] freeze snapshot #%d written to %s (%s)", event_no, path, why);
}

void watchdog_main(void*) {
    const uint64_t limit_us = (uint64_t)cfg_int("watchdog", 8) * 1000000ull;
    const uint64_t freeze_us = (uint64_t)cfg_int("freeze_secs", 10) * 1000000ull;
    const uint64_t dump_us = (uint64_t)cfg_int("freeze_dump", 0) * 1000000ull;
    uint64_t last_presented = g_last_presented.load(std::memory_order_relaxed);
    uint64_t last_change = plat::now_us();
    uint64_t last_report = 0;
    uint64_t combo_since = 0;
    Progress prog = read_progress();
    uint64_t prog_change = plat::now_us();
    int events = 0;
    uint64_t next_event_us = freeze_us;   // the stall length at which the next snapshot is taken (10 s, then 30 s, 90 s ...)
    bool dumped = false;
    uint64_t slept_from = plat::now_us();
    while (!g_wd_stop.load(std::memory_order_relaxed)) {
        plat::sleep_us(250000);
        const uint64_t now = plat::now_us();
        // If this thread's own 250 ms sleep took over 2 s, the whole process was stopped (PS button / LiveArea, suspend
        // and resume, or a system dialog) or this thread was not served. Restart the stall windows so freeze_dump never
        // faults a process that was merely suspended.
        if (now - slept_from > 2000000ull) {
            plat::logf("[watchdog] own sleep took %.1f s (process suspended?): stall windows restarted", (now - slept_from) / 1e6);
            prog = read_progress();
            prog_change = now;
            events = 0;
            next_event_us = freeze_us;
            dumped = false;
            last_change = now;
            last_report = 0;
            slept_from = plat::now_us();
            continue;
        }
        struct SleptFrom {   // the next sleep is timed from the end of this pass (a snapshot's card writes are not part of the sleep)
            uint64_t& v;
            ~SleptFrom() { v = plat::now_us(); }
        } slept_from_guard{slept_from};
        // Last resort out of a game that no longer reads the pad: START+SELECT+L+R (or L2+R2) held for 3 s ends the process.
        {
            plat::PadState pad;
            const uint32_t face = plat::PAD_START | plat::PAD_SELECT;
            const uint32_t lr1 = plat::PAD_LTRIGGER | plat::PAD_RTRIGGER;
            const uint32_t lr2 = plat::PAD_L2 | plat::PAD_R2;
            if (plat::pad_poll(&pad) && (pad.buttons & face) == face &&
                (((pad.buttons & lr1) == lr1) || (pad.has_ext_triggers && (pad.buttons & lr2) == lr2))) {
                if (combo_since == 0) combo_since = now;
                if (now - combo_since >= 3000000ull) {
                    plat::logf("quit: START+SELECT+L+R held for 3 s while the game does not respond; exiting now");
                    plat::log_flush();
                    plat::exit_process(0);
                }
            } else {
                combo_since = 0;
            }
        }
        // Nothing moves at all: the whole-process freeze (also a stalled helper core, which silences the log with it).
        if (freeze_us > 0) {
            const Progress now_prog = read_progress();
            if (!(now_prog == prog)) {
                if (events > 0) plat::logf("[watchdog] progress resumed after %.1f s", (now - prog_change) / 1e6);
                prog = now_prog;
                prog_change = now;
                events = 0;
                next_event_us = freeze_us;
                dumped = false;
            } else {
                const uint64_t stalled = now - prog_change;
                if (stalled >= next_event_us && events < 6) {
                    events++;
                    next_event_us = stalled * 3;
                    write_freeze_snapshot("no flip, presentation, guest import call, GL swap or hardware decode", stalled, events, now_prog);
                }
                if (dump_us > 0 && !dumped && stalled >= dump_us) {
                    dumped = true;
                    static const char msg[] = "freeze_dump: still no progress: faulting on purpose now so the console writes a psp2core dump of every thread\n";
                    char path[300];
                    freeze_path(path, sizeof(path));
                    plat::file_write_sync(path, msg, sizeof(msg) - 1, true);
                    volatile uint32_t* bad = reinterpret_cast<volatile uint32_t*>(0x10);
                    *bad = 0xF0E0D0C0u;
                }
            }
        }
        const uint64_t flips = bringup::flip_count();
        const auto presented = g_last_presented.load(std::memory_order_relaxed);
        if (presented != last_presented) {
            if (last_report) plat::logf("[watchdog] presentations resumed after %.1f s", (now - last_change) / 1e6);
            last_presented = presented;
            last_change = now;
            last_report = 0;
            continue;
        }
        if (limit_us == 0 || now - last_change < limit_us || (last_report && now - last_report < 10000000ull)) continue;
        last_report = now;
        const char* lib = g_last_library.load(std::memory_order_relaxed);
        std::string name = "?";
        if (psprecomp::Runtime* rt = g_rt.load(std::memory_order_acquire); rt && lib) {
            const auto n = rt->nids().resolve(std::string(lib), g_last_nid.load(std::memory_order_relaxed));
            if (n) name = *n;
        }
        plat::logf("[watchdog] no presentation observed for %.1f s (guest flips=%llu, presented=%llu) | last HLE import %s | %u imports so far | guest pc 0x%08X | gl %s", (now - last_change) / 1e6,
                   (unsigned long long)flips, (unsigned long long)presented, name.c_str(), (unsigned)g_import_calls.load(std::memory_order_relaxed), g_cpu_pc(),
                   plat::gl_is_ready() ? "up" : "down");
        plat::log_flush();
    }
}

void set_runtime(void* runtime) {
    psprecomp::Runtime* rt = static_cast<psprecomp::Runtime*>(runtime);
    g_rt.store(rt, std::memory_order_release);
    if (rt != nullptr) {
        g_trace_left = (uint32_t)cfg_int("trace_hle", 0);
        g_hle_top = (int)cfg_int("hle_top", 0);
        // The pre-import hook is the watchdog's source of "last call" too, so it is always installed (three relaxed stores per import).
        if (!app::prof::install_hle_hooks(on_import)) psprecomp::set_runtime_pre_import_hook(on_import);
    } else {
        psprecomp::set_runtime_pre_import_hook(nullptr);
        app::prof::remove_hle_hooks();
    }
}

void install() {
    if (g_installed) return;
    g_installed = true;
    phase::set_clock(&plat::now_us);
    g_last = take();
    g_minute_mark = g_last.t_us;
    kernel().add_vblank_hook([] {
        if (plat::now_us() - g_last.t_us >= 1000000ull) report("");
    });
    plat::logf("status: per-second [stat] lines enabled");
    if ((cfg_int("watchdog", 8) > 0 || cfg_int("freeze_secs", 10) > 0) && !g_wd_thread) {
        plat::ThreadDesc d;
        d.name = "watchdog";
        d.fn = &watchdog_main;
        d.stack_bytes = 64 * 1024;
        d.core = cfg_int("watchdog_core", 0) == 2 ? 2 : plat::helper_core();   // Use measured helper_core() by default; watchdog_core=2 pins to core 2.
        d.priority = -8;   // it sleeps 250 ms between 20 us of work: above the helpers, so a busy helper cannot starve it
        g_wd_thread = plat::thread_start(d);
    }
}

void shutdown() {
    g_wd_stop.store(true);
    if (g_wd_thread) {
        plat::thread_join(g_wd_thread);
        g_wd_thread = nullptr;
    }
}

}  // namespace app::status
