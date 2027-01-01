#include "app_prof.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "app_config.h"
#include "platform.h"

#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/exec.hpp"
#include "psprecomp/guest_prof.hpp"
#include "kernel/kernel.hpp"
#include "perf/bringup_stats.hpp"
#include "perf/phase_timers.hpp"

namespace app::prof {
namespace {

using namespace portablekit;

// ---- hle_prof: the imports that cost the guest's core most in the last second, with calls, time spent inside the call (us, the clock
// resolves 1 us: short calls are under-counted, read it as a ranking) and how many of the calls switched threads (their time
// includes whatever the other threads ran meanwhile and is kept apart in "sw"). Flat table, no allocation or map on the call path.
struct ProfEntry {
    const char* lib = nullptr;
    size_t lib_len = 0;
    uint32_t nid = 0;
    uint64_t calls = 0, inline_us = 0, sw_calls = 0, sw_us = 0, max_inline_us = 0;
};
constexpr size_t kProfSlots = 1024;
ProfEntry g_hle[kProfSlots];
struct Pending {
    uint64_t t0 = 0, switches = 0;
    ProfEntry* entry = nullptr;
};
Pending g_pending[128];   // by guest thread uid: a call that blocks lets other threads make their own calls meanwhile
int g_hle_top = 0;
psprecomp::RuntimePreImportHook g_inner_hook = nullptr;

ProfEntry* hle_find(const char* lib, size_t len, uint32_t nid) {
    size_t h = (size_t)(((uintptr_t)lib >> 3) * 0x9E3779B1u ^ nid * 0x85EBCA6Bu) & (kProfSlots - 1);
    for (size_t probe = 0; probe < kProfSlots; probe++, h = (h + 1) & (kProfSlots - 1)) {
        ProfEntry& e = g_hle[h];
        if (e.lib == nullptr) { e.lib = lib; e.lib_len = len; e.nid = nid; return &e; }
        if (e.lib == lib && e.nid == nid) return &e;
    }
    return nullptr;
}
void hle_pre(psprecomp::Runtime& rt, std::string_view library, uint32_t nid, psprecomp::AllegrexContext& ctx) {
    if (g_inner_hook) g_inner_hook(rt, library, nid, ctx);
    Pending& p = g_pending[(uint32_t)kernel().current_uid() & 127u];
    p.entry = hle_find(library.data(), library.size(), nid);
    p.switches = kernel().switch_count();
    p.t0 = plat::now_us();
}
void hle_post(psprecomp::Runtime&, psprecomp::AllegrexContext&) {
    Pending& p = g_pending[(uint32_t)kernel().current_uid() & 127u];
    if (p.entry == nullptr) return;
    const uint64_t dt = plat::now_us() - p.t0;
    ProfEntry& e = *p.entry;
    e.calls++;
    if (kernel().switch_count() != p.switches) { e.sw_calls++; e.sw_us += dt; }
    else { e.inline_us += dt; if (dt > e.max_inline_us) e.max_inline_us = dt; }
    p.entry = nullptr;
}
void hle_line(psprecomp::Runtime& rt, double per_frame) {
    std::vector<const ProfEntry*> order;
    for (const ProfEntry& e : g_hle) if (e.lib != nullptr && e.calls != 0) order.push_back(&e);
    std::sort(order.begin(), order.end(), [](const ProfEntry* x, const ProfEntry* y) { return x->inline_us + x->sw_us > y->inline_us + y->sw_us; });
    std::string out;
    for (size_t i = 0; i < order.size() && i < (size_t)g_hle_top; i++) {
        const ProfEntry& e = *order[i];
        const auto name = rt.nids().resolve(std::string(e.lib, e.lib_len), e.nid);
        const uint64_t plain = e.calls - e.sw_calls;
        char one[200];
        std::snprintf(one, sizeof(one), " %s=%.1f/f %.2fus(max %lluus; sw %.1f/f %.0fus)", name ? name->c_str() : "?", e.calls * per_frame,
                      (double)e.inline_us / (double)(plain ? plain : 1), (unsigned long long)e.max_inline_us, e.sw_calls * per_frame,
                      e.sw_calls ? (double)e.sw_us / (double)e.sw_calls : 0.0);
        out += one;
    }
    plat::logf("[hleprof] top by time (calls/frame, mean inline us, switching calls/frame, mean us incl. other threads):%s", out.c_str());
    for (ProfEntry& e : g_hle) e = ProfEntry{};   // the table lives one second
}

// ---- [core0]: what the guest's core spends outside the game's code, per presented frame.
struct Counters {
    static constexpr unsigned kCount = 19;
    uint32_t v[kCount];
};
Counters take_counters() {
    const phase::AtracAheadCounters& a = phase::g_atrac_ahead;
    const phase::SasCounters& s = phase::g_sas;
    return {{phase::total_us(phase::Decode), phase::total_us(phase::DecodeBg), a.jobs.load(), a.hits.load(), a.waits.load(), a.wait_us.load(),
             a.sync.load(), a.dd_calls.load(), a.dd_us.load(), a.dd_load_us.load(), a.dd_trim_us.load(), a.dd_ahead_us.load(),
             s.renders.load(), s.noise.load(), s.fast_unity.load(), s.fast_resample.load(), s.slow.load(), s.blocks.load(),
             (uint32_t)psprecomp::exec_stats().hle_calls}};
}
void core0_line(const Counters& from, const Counters& to, uint64_t switches, double per_frame) {
    double d[Counters::kCount];
    for (unsigned i = 0; i < Counters::kCount; i++) d[i] = (uint32_t)(to.v[i] - from.v[i]);
    const double f = per_frame, calls = d[7] > 0 ? d[7] : 1.0;
    const Kernel::IdleStats is = kernel().take_idle_stats();
    const Kernel::FinishStats fs = kernel().take_finish_stats();
    // dec = ATRAC/H.264 decoding on the guest thread, dec_bg = on the helper core. atrac = decode-ahead frames: jobs sent, taken (hit),
    // found unfinished (wait, and the wait in us a frame), decoded on the guest thread (sync). idle = sleeps that ended on the timer,
    // their lateness, sleeps cut short (sig) and busy-wait (idle_spin_us).
    plat::logf("[core0] per frame: dec=%.2fms dec_bg=%.2fms | atrac jobs=%.2f hit=%.2f wait=%.2f (%.0fus) sync=%.2f | hle=%.0f sw=%.1f | "
               "idle n=%llu late avg=%lluus max=%lluus sig=%llu spin=%.2fms (idle_spin_us=%llu)",
               d[0] * f / 1000.0, d[1] * f / 1000.0, d[2] * f, d[3] * f, d[4] * f, d[5] * f, d[6] * f, d[18] * f, switches * f,
               (unsigned long long)is.sleeps, (unsigned long long)(is.sleeps ? is.late_us / is.sleeps : 0), (unsigned long long)is.late_max_us,
               (unsigned long long)is.signalled, is.spun_us / 1000.0 * f, (unsigned long long)kernel().idle_spin_us());
    // sceAtracDecodeData's own time (us a call), the SAS renders and voices by path, and finish_light (skipped / ran the scheduler).
    plat::logf("[core0] detail: atrac_dd calls=%.2f/f mean=%.0fus (load %.0f trim %.0f ahead %.0f) max=%uus | sas renders=%.2f/f voices "
               "noise=%.2f unity=%.2f resample=%.2f slow=%.2f blocks=%.1f /f | finish_light skipped=%.1f/f ran=%.1f/f",
               d[7] * f, d[8] / calls, d[9] / calls, d[10] / calls, d[11] / calls, (unsigned)phase::g_atrac_ahead.dd_max_us.exchange(0u),
               d[12] * f, d[13] * f, d[14] * f, d[15] * f, d[16] * f, d[17] * f, fs.light * f, fs.full * f);
}

// ---- the sampling profiler
plat::Thread* g_sampler = nullptr;

void write_dump(const char* why) {
    std::string text;
    psprecomp::gprof::dump([](const char* line, void* user) { static_cast<std::string*>(user)->append(line).push_back('\n'); }, &text);
    char path[300];
    if (plat::path_resolve(plat::Root::Data, "gprof.txt", path, sizeof(path)) && plat::file_write_sync(path, text.data(), text.size(), false))
        plat::logf("[gprof] %s: %u bytes of raw totals in %s", why, (unsigned)text.size(), path);
    else
        plat::logf("[gprof] %s: could not write gprof.txt", why);
}

// ---- the once-a-second work, on the kernel thread
struct Tick {
    psprecomp::Runtime* rt = nullptr;
    bool core0 = false;
    uint64_t start_us = 0, last_us = 0, last_flips = 0, last_switches = 0;
    uint64_t from_us = 0, dump_us = 0;   // after start_us; 0 = not (or already done)
    Counters last{};
} g_tick;

void on_vblank() {
    Tick& t = g_tick;
    const uint64_t now = plat::now_us();
    if (g_sampler) {
        if (t.from_us && now - t.start_us >= t.from_us) {
            t.from_us = 0;
            psprecomp::gprof::reset_totals();
            plat::logf("[gprof] totals start again here (aot_prof_from_s)");
        }
        if (t.dump_us && now - t.start_us >= t.dump_us) {
            t.dump_us = 0;
            psprecomp::gprof::final_report();
            write_dump("aot_prof_dump_s");
        }
    }
    if ((!t.core0 && g_hle_top <= 0) || now - t.last_us < 1000000ull) return;
    const uint64_t flips = bringup::flip_count(), switches = kernel().switch_count();
    const double per_frame = 1.0 / (double)std::max<uint64_t>(flips - t.last_flips, 1u);
    if (t.core0) {
        const Counters c = take_counters();
        core0_line(t.last, c, switches - t.last_switches, per_frame);
        t.last = c;
    }
    if (g_hle_top > 0) hle_line(*t.rt, per_frame);
    t.last_us = now;
    t.last_flips = flips;
    t.last_switches = switches;
}

}  // namespace

#if defined(INFECTED_AOT_ONLY)
void aot_options(psprecomp::arm_aot::AotCompileOptions& opts) {
    opts.profile_level = cfg_int("aot_prof", 0) > 0 ? 1u : 0u;
    if (opts.profile_level == 0u || opts.cache_path.empty()) return;
    // The marks are in the cache's flags hash already; the file of its own keeps the normal cache from being overwritten.
    char path[256];
    if (plat::path_resolve(plat::Root::Data, "aot_cache_prof_v1.bin", path, sizeof(path))) opts.cache_path = path;
    else opts.cache_path.clear();
    plat::logf("[gprof] aot_prof=1: function marks compiled into the AOT code (cache %s)", opts.cache_path.c_str());
}

void sampler_start(const psprecomp::arm_aot::AotProgram& program) {
    if (cfg_int("aot_prof", 0) <= 0 || !program.ready()) return;
    if (!plat::core3_usable()) {
        plat::logf("[gprof] core 3 is not usable: the sampler would take a game core; profiler not started");
        return;
    }
    psprecomp::gprof::Config pc;
    pc.sample_us = (std::uint32_t)std::max<long>(100, cfg_int("aot_prof_period_us", 500));
    pc.spike_ms = (double)std::max<long>(1, cfg_int("aot_prof_spike_ms", 18));
    pc.top = (std::uint32_t)std::max<long>(1, cfg_int("aot_prof_top", 20));
    pc.cum_every_s = (std::uint32_t)std::max<long>(0, cfg_int("aot_prof_cum_s", 30));
    psprecomp::gprof::configure(pc, [](const char* line) { plat::logf("%s", line); }, [](std::uint32_t us) { plat::sleep_us(us); },
                                []() -> std::uint64_t { return plat::now_us(); });
    const std::vector<std::uint32_t>& pcs = program.function_pcs();
    psprecomp::gprof::set_function_table(pcs.data(), (std::uint32_t)pcs.size());
    psprecomp::gprof::enable();
    plat::ThreadDesc d;
    d.name = "gprof-sampler";
    d.fn = &psprecomp::gprof::sampler_main;
    d.core = 3;
    d.stack_bytes = 64 * 1024;
    g_sampler = plat::thread_start(d);
    if (!g_sampler) psprecomp::gprof::stop();
    plat::logf("[gprof] on: %u functions, sample %u us, spike > %.0f ms (sampler thread %s)", (unsigned)pcs.size(), (unsigned)pc.sample_us,
               pc.spike_ms, g_sampler ? "started" : "FAILED");
}
#endif

bool install_hle_hooks(psprecomp::RuntimePreImportHook inner) {
    g_hle_top = (int)cfg_int("hle_prof", 0);
    if (g_hle_top <= 0) return false;
    // A requested import trace owns both hooks; replacing them would silently lose its calls.
    if (!cfg_str("trace_calls", "").empty() || !cfg_str("call_log", "").empty() || !cfg_str("bench", "").empty()) {
        plat::logf("[hleprof] off: trace_calls, call_log or bench is set and uses the import hooks");
        g_hle_top = 0;
        return false;
    }
    g_inner_hook = inner;
    psprecomp::set_runtime_pre_import_hook(hle_pre);
    psprecomp::set_runtime_post_import_hook(hle_post);
    plat::logf("[hleprof] hle_prof=%d: every system call is timed", g_hle_top);
    return true;
}

void remove_hle_hooks() {
    if (g_hle_top > 0) psprecomp::set_runtime_post_import_hook(nullptr);
}

void install(psprecomp::Runtime& runtime) {
    Tick& t = g_tick;
    t.rt = &runtime;
    t.core0 = cfg_bool("core0_stats", false);
    const bool sampling = cfg_int("aot_prof", 0) > 0;
    if (!t.core0 && !sampling && cfg_int("hle_prof", 0) <= 0) return;
    t.start_us = t.last_us = plat::now_us();
    t.last_flips = bringup::flip_count();
    t.last_switches = kernel().switch_count();
    t.from_us = (uint64_t)std::max<long>(0, cfg_int("aot_prof_from_s", 0)) * 1000000ull;
    t.dump_us = (uint64_t)std::max<long>(0, cfg_int("aot_prof_dump_s", 0)) * 1000000ull;
    t.last = take_counters();
    kernel().add_vblank_hook(&on_vblank);
}

void finish() {
    if (!g_sampler) return;
    psprecomp::gprof::final_report();
    write_dump("end of the run");
    psprecomp::gprof::stop();
    plat::thread_join(g_sampler);
    g_sampler = nullptr;
}

}  // namespace app::prof
