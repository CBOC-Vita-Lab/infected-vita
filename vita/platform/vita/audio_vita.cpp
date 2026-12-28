// platform/vita/audio_vita.cpp - audio out: lock-free SPSC ring -> pump thread (core 2) -> sceAudioOutOutput.
// Producer: plat::audio_write (any one thread, wait-free). Consumer: the pump thread created by audio_open.
// SDK facts (psp2/audioout.h, FW 3.60 documentation): MAIN requires 48000 Hz; BGM/VOICE accept every SceAudioOutSampleRate
// (incl. 44100) except 44184; len must be a multiple of SCE_AUDIO_MIN_LEN (64) and <= SCE_AUDIO_MAX_LEN (65472).
#include "../platform.h"
#include "../progress_beat.h"
#include "../audio_rate.h"
#include "../audio_resample.h"
#include "../retry.h"

#include <atomic>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include <psp2/audioout.h>

#if defined(__vita__)
extern "C" __attribute__((weak)) void infected_vfp_enable_ftz(void);
#endif

namespace plat {
namespace {

constexpr uint32_t kFadeFrames = 96;   // ~2 ms at 48 kHz
constexpr uint32_t kFadeStep = (65536u + kFadeFrames - 1u) / kFadeFrames;
constexpr uint64_t kGapFilterUs = 250000ull;   // 250 ms: filter suspend/resume spikes from rate/underrun/late state

struct Audio {
    bool open = false;
    int16_t* ring = nullptr;         // ring_frames * 2 samples
    uint32_t mask = 0;               // ring_frames - 1
    alignas(64) std::atomic<uint32_t> head{0};   // producer index in frames (free running)
    alignas(64) std::atomic<uint32_t> tail{0};   // consumer index in frames (free running)
    std::atomic<bool> run{false};
    std::atomic<bool> paused{false}; // true while settings menu pauses guest: emit silence without draining the sink
    std::atomic<bool> armed{false};  // set at the first audio_write; before that silence is not an underrun
    std::atomic<uint32_t> volume_q16{65536};
    int port = -1;
    int src_rate = 44100;
    int dst_rate = 48000;
    int grain = 1024;
    bool resample = false;
    Thread* th = nullptr;
    AudioTarget target_fn = nullptr; // ... and the lead it should settle at (the sink's cushion)
    AudioFill fill = nullptr;        // pull mode: how far ahead of the device the producers are (for the rate follower)
    RateControl rate;                // follows it
    AudioSource source = nullptr;    // pull mode: the pump takes its source frames from here instead of the ring (set before audio_open)
    int16_t* out[2] = {nullptr, nullptr}; // ping-pong PCM buffers (grain * 2 each) so CPU never overwrites live DMA
    int16_t* silent = nullptr;            // dedicated zeroed grain buffer for post-resume port probe
    uint32_t buf_idx = 0;                 // active CPU buffer index; toggled ^= 1 after sceAudioOutOutput
    int16_t* stg = nullptr;          // staging for the resampler (source frames; frame 0 is the history frame), capacity stg_cap
    uint32_t stg_cap = 0, stg_n = 0;
    uint32_t phase = 0;              // 16.16 position measured from stg frame 1
    int last_src_rate = 0;           // tracks source rate switches to reset resampler history cleanly
    uint32_t vol_cur = 65536;        // current volume_q16 in use (for smooth 21 ms ramp)
    bool vol_init = false;
    uint32_t fade_q16 = 0;           // 16.16 gain (0..65536) for bidirectional fade-in on open/resume/reopen/post-gap
    int16_t last_l = 0, last_r = 0;  // last pre-volume emitted sample across period boundaries
    bool was_paused = false;
    // stats (single writer each; relaxed)
    std::atomic<uint64_t> periods{0}, frames_in{0}, frames_out{0}, underruns{0}, underrun_frames{0}, overruns{0}, out_errors{0};
    std::atomic<uint32_t> max_out_us{0};
    std::atomic<uint32_t> reopens{0}, reopen_failures{0}, late_periods{0}, fades{0};
    std::atomic<bool> resumed{false};   // the console slept: the port is checked at the next period
    std::atomic<uint32_t> resume_epoch{0}; // bumped on resume to arm the 150 ms drain-stall watchdog
    std::atomic<uint32_t> out_seq{0};      // incremented after each sceAudioOutOutput returns
    std::atomic<int> live_port{-1};        // atomic mirror of port for safe watchdog release if output wedges
    std::atomic<uint32_t> port_gen{0};     // incremented on every reopen_port() so watchdog never kills a fresh port
    std::atomic<uint32_t> watch_trips{0};
    uint32_t watch_seen_epoch = 0;
    uint32_t watch_seq = 0;
    uint32_t watch_gen = 0;
    uint64_t watch_start_us = 0;
    bool watch_active = false;
    SceAudioOutPortType type = SCE_AUDIO_OUT_PORT_TYPE_MAIN;   // what was opened, to open it again
    int open_rate = 48000;
    AudioStats st_static;            // port_rate/type/grain/open_rc/resampling filled at open
};
Audio g;

uint32_t ring_count() { return g.head.load(std::memory_order_acquire) - g.tail.load(std::memory_order_relaxed); }

// copy `n` frames from the ring (consumer side) without advancing tail
void ring_peek(int16_t* dst, uint32_t offset_frames, uint32_t n) {
    uint32_t t = g.tail.load(std::memory_order_relaxed) + offset_frames;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = (t + i) & g.mask;
        dst[2 * i] = g.ring[2 * idx];
        dst[2 * i + 1] = g.ring[2 * idx + 1];
    }
}

bool fade_on = true;    // config.txt audio_fade
bool retry_on = true;   // config.txt audio_retry

void apply_fade_in(int16_t* out, uint32_t frames) {
    for (uint32_t i = 0; i < frames && g.fade_q16 < 65536u; i++) {
        const int32_t gain = (int32_t)g.fade_q16;
        out[2 * i]     = (int16_t)(((int32_t)out[2 * i]     * gain) >> 16);
        out[2 * i + 1] = (int16_t)(((int32_t)out[2 * i + 1] * gain) >> 16);
        g.fade_q16 += kFadeStep;
        if (g.fade_q16 > 65536u) g.fade_q16 = 65536u;
    }
}

void release_port_drained() {
    const int p = g.live_port.exchange(-1, std::memory_order_acq_rel);
    g.port = -1;
    if (p >= 0) {
        sceAudioOutOutput(p, nullptr);   // drain live DMA before releasing port to avoid hang/pop
        sceAudioOutReleasePort(p);
    }
}

bool reopen_port(const char* why, int rc) {
    for (int attempt = 1; attempt <= 3; attempt++) {
        const int old_p = g.live_port.exchange(-1, std::memory_order_acq_rel);
        g.port = -1;
        if (old_p >= 0) {
            // Never call sceAudioOutOutput(old_p, nullptr) on a dead/wedged port: release directly.
            sceAudioOutReleasePort(old_p);
        }
        const int port = sceAudioOutOpenPort(g.type, g.grain, g.open_rate, SCE_AUDIO_OUT_MODE_STEREO);
        if (port >= 0) {
            g.port_gen.fetch_add(1u, std::memory_order_release);
            g.port = port;
            g.live_port.store(port, std::memory_order_release);
            g.fade_q16 = 0;
            g.last_l = g.last_r = 0;
            g.reopens.fetch_add(1, std::memory_order_relaxed);
            logf("audio: the port was opened again after %s (0x%08X): port %d, try %d", why, (unsigned)rc, port, attempt);
            return true;
        }
        logf("audio: opening the port again failed (0x%08X), try %d of 3", (unsigned)port, attempt);
        sleep_us(50000);
    }
    g.reopen_failures.fetch_add(1, std::memory_order_relaxed);
    return false;
}

// After a resume the port may be dead without an error code: a silent buffer written to it shows it (a dead port answers < 0).
void check_port_after_resume() {
    g.fade_q16 = 0;
    g.last_l = g.last_r = 0;
    if (g.port < 0) {
        if (retry_on) reopen_port("the resume (no port)", -1);
        return;
    }
    const int rc = sceAudioOutGetRestSample(g.port);
    if (rc < 0) {
        if (retry_on) reopen_port("the resume (rest sample)", rc);
        return;
    }
    if (g.silent) {
        const int probe_rc = sceAudioOutOutput(g.port, g.silent);
        if (probe_rc < 0) {
            if (retry_on) reopen_port("the resume (silent probe)", probe_rc);
            return;
        }
    }
    logf("audio: the port answers after the resume (rest sample %d)", rc);
}

void pump_main(void*) {
#if defined(__vita__)
    if (infected_vfp_enable_ftz) infected_vfp_enable_ftz();
#endif
    uint64_t last_done = 0;
    bool gap_recovery = false;
    const uint64_t period_us = g.dst_rate > 0 ? (uint64_t)g.grain * 1000000ull / (uint64_t)g.dst_rate : 0;
    while (g.run.load(std::memory_order_acquire)) {
        const uint64_t iter_start = now_us();
        if (last_done != 0 && iter_start - last_done >= kGapFilterUs) {
            gap_recovery = true;
            g.fade_q16 = 0;
            g.last_l = g.last_r = 0;
            if (!g.source) g.armed.store(false, std::memory_order_relaxed);
        }
        if (g.resumed.exchange(false)) {
            check_port_after_resume();
            gap_recovery = true;
            if (!g.source) g.armed.store(false, std::memory_order_relaxed);
        }
        const uint32_t grain = (uint32_t)g.grain;
        int16_t* const out = g.out[g.buf_idx];
        uint32_t produced = 0;      // frames of valid audio in `out`
        uint32_t missing = 0;
        if (g.paused.load(std::memory_order_acquire)) {
            memset(out, 0, (size_t)grain * 4);
            if (!g.was_paused && fade_on && (g.last_l != 0 || g.last_r != 0)) {
                const uint32_t n = grain < kFadeFrames ? grain : kFadeFrames;
                const int32_t l = g.last_l, r = g.last_r;
                for (uint32_t i = 0; i < n; i++) {
                    out[2 * i]     = (int16_t)((l * (int32_t)(kFadeFrames - i)) / (int32_t)(kFadeFrames + 1u));
                    out[2 * i + 1] = (int16_t)((r * (int32_t)(kFadeFrames - i)) / (int32_t)(kFadeFrames + 1u));
                }
                g.fades.fetch_add(1, std::memory_order_relaxed);
            }
            g.was_paused = true;
            g.fade_q16 = 0;
            g.last_l = g.last_r = 0;
            produced = grain;
        } else {
            g.was_paused = false;
            if (!g.resample) {
                if (g.source) {
                    g.source(out, grain);
                    produced = grain;
                    g.frames_in.fetch_add(grain, std::memory_order_relaxed);
                } else {
                    uint32_t avail = ring_count();
                    produced = avail < grain ? avail : grain;
                    ring_peek(out, 0, produced);
                    g.tail.fetch_add(produced, std::memory_order_release);
                    missing = grain - produced;
                }
            } else {
                if (g.src_rate != g.last_src_rate) {
                    if (g.last_src_rate != 0) {
                        g.stg_n = 1;
                        g.phase = 0;
                        if (g.stg && g.stg_cap >= 1) {
                            g.stg[0] = 0;
                            g.stg[1] = 0;
                        }
                        g.rate = RateControl{};
                    }
                    g.last_src_rate = g.src_rate;
                }
                uint32_t step = (uint32_t)(((uint64_t)g.src_rate << 16) / (uint32_t)g.dst_rate);   // source frames per output frame, 16.16
                if (g.target_fn) {
                    const int64_t t = g.target_fn();
                    if (t > 0) g.rate.target = (float)t;
                }
                if (g.fill) {
                    // 250 ms gap filter: pass -1 during gap recovery so suspend/resume spikes do not poison rate/integral state.
                    step = g.rate.update(step, gap_recovery ? -1 : g.fill());
                }
                const uint32_t need = resample_cubic_need(g.phase, step, grain);                           // source frames touched this period
                // top up the staging buffer: from the source callback (pull mode: it always delivers, silence where nothing was written)
                // or from the ring
                if (g.stg_n < need) {
                    uint32_t take = need - g.stg_n;
                    if (g.stg_n + take > g.stg_cap) take = g.stg_cap - g.stg_n;
                    if (g.source) {
                        g.source(g.stg + 2 * g.stg_n, take);
                        g.frames_in.fetch_add(take, std::memory_order_relaxed);
                    } else {
                        uint32_t avail = ring_count();
                        if (take > avail) take = avail;
                        ring_peek(g.stg + 2 * g.stg_n, 0, take);
                        g.tail.fetch_add(take, std::memory_order_release);
                    }
                    g.stg_n += take;
                }
                uint32_t pos = g.phase;
                const size_t i = resample_cubic(g.stg, g.stg_n, pos, step, out, grain);
                produced = (uint32_t)i;
                missing = grain - (uint32_t)i;
                uint32_t consumed = pos >> 16;   // the frame before the next position stays as the new history frame
                if (consumed > g.stg_n) consumed = g.stg_n;
                if (consumed) {
                    memmove(g.stg, g.stg + 2 * consumed, (size_t)(g.stg_n - consumed) * 4);
                    g.stg_n -= consumed;
                }
                g.phase = pos & 0xFFFF;
                // "frames_out" counts source frames
                g.frames_out.fetch_add(consumed, std::memory_order_relaxed);
            }
            if (!g.resample) g.frames_out.fetch_add(produced, std::memory_order_relaxed);
            if (fade_on && produced > 0 && g.fade_q16 < 65536u) {
                apply_fade_in(out, produced);
            }
            if (produced > 0) {
                g.last_l = out[2 * (produced - 1)];
                g.last_r = out[2 * (produced - 1) + 1];
            }
            if (missing) {
                memset(out + 2 * produced, 0, (size_t)missing * 4);
                if (fade_on && (g.last_l != 0 || g.last_r != 0)) {   // hold the last frame and run it down over ~2 ms (96 frames at 48 kHz) instead of a step
                    const uint32_t n = missing < kFadeFrames ? missing : kFadeFrames;
                    const int32_t l = g.last_l, r = g.last_r;
                    for (uint32_t i = 0; i < n; i++) {
                        out[2 * (produced + i)]     = (int16_t)((l * (int32_t)(kFadeFrames - i)) / (int32_t)(kFadeFrames + 1u));
                        out[2 * (produced + i) + 1] = (int16_t)((r * (int32_t)(kFadeFrames - i)) / (int32_t)(kFadeFrames + 1u));
                    }
                    g.fades.fetch_add(1, std::memory_order_relaxed);
                }
                g.fade_q16 = 0;
                if (missing >= kFadeFrames) {
                    g.last_l = g.last_r = 0;
                } else {
                    g.last_l = out[2 * (grain - 1)];
                    g.last_r = out[2 * (grain - 1) + 1];
                }
                if (!gap_recovery && g.armed.load(std::memory_order_relaxed)) {
                    g.underruns.fetch_add(1, std::memory_order_relaxed);
                    g.underrun_frames.fetch_add(missing, std::memory_order_relaxed);
                }
            }
        }
        const uint32_t vol = g.volume_q16.load(std::memory_order_relaxed);
        if (!g.vol_init) {
            g.vol_cur = vol;
            g.vol_init = true;
        }
        if (g.vol_cur != vol) {
            // Ramp linearly across this period (~21 ms) from the previous gain to avoid clicks on volume/mute changes.
            // When volume is steady nothing here runs and output stays identical.
            const int64_t from = g.vol_cur, to = vol;
            for (uint32_t k = 0; k < grain; k++) {
                const int64_t gain = from + (to - from) * (int64_t)(k + 1) / (int64_t)grain;
                out[2 * k]     = (int16_t)(((int64_t)out[2 * k]     * gain) >> 16);
                out[2 * k + 1] = (int16_t)(((int64_t)out[2 * k + 1] * gain) >> 16);
            }
            g.vol_cur = vol;
        } else if (vol != 65536) {
            uint32_t k = 0;
#if defined(__ARM_NEON)
            const int32x4_t v_vol = vdupq_n_s32((int32_t)vol);
            for (; k + 8 <= grain * 2; k += 8) {
                const int16x8_t s = vld1q_s16(out + k);
                const int16x4_t lo = vshrn_n_s32(vmulq_s32(vmovl_s16(vget_low_s16(s)), v_vol), 16);
                const int16x4_t hi = vshrn_n_s32(vmulq_s32(vmovl_s16(vget_high_s16(s)), v_vol), 16);
                vst1q_s16(out + k, vcombine_s16(lo, hi));
            }
#endif
            for (; k < grain * 2; k++) out[k] = (int16_t)(((int32_t)out[k] * (int32_t)vol) >> 16);
        }
        if (g.resumed.exchange(false)) {
            check_port_after_resume();
            gap_recovery = true;
            if (!g.source) g.armed.store(false, std::memory_order_relaxed);
            if (fade_on && !g.was_paused) apply_fade_in(out, grain);
        }
        bool submitted = false;
        uint64_t t0 = now_us();
        int rc = -1;
        const int active_port = g.live_port.load(std::memory_order_acquire);
        if (active_port >= 0) {
            submitted = true;
            beat(kBeatAudio, "audio-out");
            rc = sceAudioOutOutput(active_port, out);
            beat(kBeatAudio, "audio-done");
            g.out_seq.fetch_add(1, std::memory_order_release);
        }
        uint64_t done = now_us();
        uint32_t dt = (uint32_t)(done - t0);
        if (rc >= 0 && gap_recovery && dt >= 150000u && retry_on) {
            // Post-resume drain-stall (> 150 ms): reopen the port cleanly so playback does not stay wedged.
            logf("audio: post-resume sceAudioOutOutput stalled %u ms; reopening port", (unsigned)(dt / 1000u));
            reopen_port("post-resume stall", 0);
        } else if (rc < 0) {
            g.out_errors.fetch_add(1, std::memory_order_relaxed);
            // Sleep or Home can take the port away: drain and release it and open it again, then play this period once more (one retry).
            if (retry_on && reopen_port("output error", rc)) {
                gap_recovery = true;
                if (fade_on && !g.was_paused) apply_fade_in(out, grain);
                t0 = now_us();
                submitted = true;
                rc = sceAudioOutOutput(g.port, out);
                g.out_seq.fetch_add(1, std::memory_order_release);
                done = now_us();
                dt = (uint32_t)(done - t0);
            }
            if (rc < 0) {
                sleep_us(5000);   // do not spin if the port went away
                done = now_us();
            }
        }
        if (submitted) g.buf_idx ^= 1u;
        bool period_was_gap = false;
        // the core-3 watchdog (only active if overridden onto core 3) and 250 ms gap filter
        if (last_done != 0) {
            const uint64_t gap = done - last_done;
            if (gap >= kGapFilterUs) {
                period_was_gap = true;
                g.fade_q16 = 0;
                g.last_l = g.last_r = 0;
                if (!g.source) g.armed.store(false, std::memory_order_relaxed);
            } else {
                if (period_us > 0 && period_is_late(gap, period_us, 3, kGapFilterUs)) g.late_periods.fetch_add(1, std::memory_order_relaxed);
                if (core3_period("audio pump", gap, period_us) && thread_set_core(nullptr, 2))
                    logf("audio pump: now on core %d", thread_current_core());
            }
        }
        if (dt >= kGapFilterUs) {
            period_was_gap = true;
            g.fade_q16 = 0;
            g.last_l = g.last_r = 0;
            if (!g.source) g.armed.store(false, std::memory_order_relaxed);
        } else if (dt > g.max_out_us.load(std::memory_order_relaxed)) {
            g.max_out_us.store(dt, std::memory_order_relaxed);
        }
        gap_recovery = period_was_gap;
        last_done = done;
        g.periods.fetch_add(1, std::memory_order_relaxed);
    }
}

}  // namespace

bool audio_open(const AudioParams& p) {
    if (g.open) return true;
    int ring_frames = p.ring_frames;
    if (ring_frames < 1024 || (ring_frames & (ring_frames - 1))) {
        logf("audio_open: ring_frames %d must be a power of two >= 1024", ring_frames);
        return false;
    }
    int grain = (p.period_frames + 63) & ~63;
    if (grain < 64) grain = 64;
    if (grain > 65472) grain = 65472;

    SceAudioOutPortType type = SCE_AUDIO_OUT_PORT_TYPE_MAIN;
    int rate = 48000;
    bool use_bgm = p.port == AudioParams::Bgm44k;
    if (use_bgm) { type = SCE_AUDIO_OUT_PORT_TYPE_BGM; rate = p.sample_rate; }
    else if (p.port == AudioParams::Auto && p.sample_rate == 48000) rate = 48000;

    int port = sceAudioOutOpenPort(type, grain, rate, SCE_AUDIO_OUT_MODE_STEREO);
    int open_rc = port;
    logf("audio_open: type=%s grain=%d rate=%d -> %d (0x%08X)", type == SCE_AUDIO_OUT_PORT_TYPE_MAIN ? "MAIN" : "BGM", grain, rate, port,
         (unsigned)port);
    if (port < 0 && use_bgm) {   // graceful: fall back to MAIN with resampling
        type = SCE_AUDIO_OUT_PORT_TYPE_MAIN; rate = 48000;
        port = sceAudioOutOpenPort(type, grain, rate, SCE_AUDIO_OUT_MODE_STEREO);
        logf("audio_open: BGM failed, fallback MAIN grain=%d rate=%d -> %d (0x%08X)", grain, rate, port, (unsigned)port);
    }
    if (port < 0) return false;

    g.type = type;
    g.open_rate = rate;
    g.src_rate = p.sample_rate;
    g.dst_rate = rate;
    g.resample = (p.sample_rate != rate);
    g.grain = grain;
    g.port = port;
    g.live_port.store(port, std::memory_order_release);
    g.port_gen.store(0, std::memory_order_relaxed);
    g.out_seq.store(0, std::memory_order_relaxed);
    g.resume_epoch.store(0, std::memory_order_relaxed);
    g.watch_trips.store(0, std::memory_order_relaxed);
    g.watch_seen_epoch = 0;
    g.watch_seq = 0;
    g.watch_gen = 0;
    g.watch_start_us = 0;
    g.watch_active = false;
    g.mask = (uint32_t)ring_frames - 1;
    g.ring = (int16_t*)memalign(64, (size_t)ring_frames * 4);
    g.out[0] = (int16_t*)memalign(64, (size_t)grain * 4);
    g.out[1] = (int16_t*)memalign(64, (size_t)grain * 4);
    g.silent = (int16_t*)memalign(64, (size_t)grain * 4);
    g.stg_cap = (uint32_t)grain * 2 + 16;
    g.stg = (int16_t*)memalign(64, (size_t)g.stg_cap * 4);
    if (!g.ring || !g.out[0] || !g.out[1] || !g.silent || !g.stg) {
        logf("audio_open: out of memory");
        free(g.ring); free(g.out[0]); free(g.out[1]); free(g.silent); free(g.stg);
        g.ring = g.out[0] = g.out[1] = g.silent = g.stg = nullptr;
        sceAudioOutReleasePort(port);
        g.port = -1;
        g.live_port.store(-1, std::memory_order_release);
        return false;
    }
    memset(g.ring, 0, (size_t)ring_frames * 4);
    memset(g.out[0], 0, (size_t)grain * 4);
    memset(g.out[1], 0, (size_t)grain * 4);
    memset(g.silent, 0, (size_t)grain * 4);
    memset(g.stg, 0, (size_t)g.stg_cap * 4);
    g.buf_idx = 0;
    g.head = 0; g.tail = 0; g.stg_n = 1; g.phase = 0;   // stg frame 0 is the (silent) history frame of the cubic
    g.last_src_rate = g.src_rate;
    g.vol_init = false;
    g.rate = RateControl{};
    g.fade_q16 = 0; g.last_l = 0; g.last_r = 0; g.was_paused = false;
    g.reopens = 0; g.reopen_failures = 0; g.late_periods = 0; g.fades = 0; g.resumed = false;
    g.periods = 0; g.frames_in = 0; g.frames_out = 0; g.underruns = 0; g.underrun_frames = 0; g.overruns = 0; g.out_errors = 0; g.max_out_us = 0;
    g.armed = false;
    g.run = true;
    g.st_static = AudioStats();
    g.st_static.port_rate = rate;
    g.st_static.port_type = (int)type;
    g.st_static.port_grain = grain;
    g.st_static.open_rc = open_rc;
    g.st_static.resampling = g.resample;

    int core = p.core < 0 ? helper_core() : p.core;   // keep Core 2 exclusive for ge-walker; high prio on Core 3 preempts background helpers
    int prio = p.priority > -24 ? -24 : p.priority;   // higher urgency (prio_abs(-24) = 0x100000E8)
    if (const char* env_core = getenv("INFECTED_AUDIO_CORE")) {
        const int c = atoi(env_core);
        if (c >= 0 && c <= 3) core = c;
    }
    if (const char* env_prio = getenv("INFECTED_AUDIO_PRIO")) {
        const int pr = atoi(env_prio);
        if (pr >= -32 && pr <= 31) prio = pr;
    }
    ThreadDesc d;
    d.name = "plat-audio";
    d.fn = pump_main;
    d.core = core;
    d.priority = prio;
    d.stack_bytes = 64 * 1024;
    g.th = thread_start(d);
    if (!g.th) {
        g.run = false;
        free(g.ring); free(g.out[0]); free(g.out[1]); free(g.silent); free(g.stg);
        g.ring = g.out[0] = g.out[1] = g.silent = g.stg = nullptr;
        sceAudioOutReleasePort(port);
        g.port = -1;
        g.live_port.store(-1, std::memory_order_release);
        return false;
    }
    g.open = true;
    logf("audio_open: ok port=%d src=%d dst=%d resample=%d ring=%d frames core=%d prio=%d", port, g.src_rate, g.dst_rate, (int)g.resample,
         ring_frames, d.core, d.priority);
    return true;
}

void audio_close() {
    if (!g.open) return;
    g.run = false;
    g.paused = false;
    if (!thread_join(g.th)) {   // a wedged pump may wake and use the buffers: they stay (and the device stays "open")
        logf("audio_close: the pump thread did not end; its buffers are not freed");
        return;
    }
    g.th = nullptr;
    release_port_drained();
    free(g.ring); free(g.out[0]); free(g.out[1]); free(g.silent); free(g.stg);
    g.ring = g.out[0] = g.out[1] = g.silent = g.stg = nullptr;
    g.open = false;
    logf("audio_close: done");
}

bool audio_is_open() { return g.open; }

void audio_note_resume() {
    g.resumed.store(true, std::memory_order_release);
    g.resume_epoch.fetch_add(1u, std::memory_order_release);
}

// 150 ms post-resume drain-stall watchdog (polled from plat-power every 100 ms): if the audio pump stays
// blocked inside sceAudioOutOutput with no progress for >= 150 ms after a resume, release the wedged port
// to unblock it so the pump reopens cleanly.
void audio_watchdog_poll() {
    if (!g.open || !g.run.load(std::memory_order_acquire) || !retry_on) {
        g.watch_active = false;
        return;
    }
    const uint32_t epoch = g.resume_epoch.load(std::memory_order_acquire);
    const uint32_t seq = g.out_seq.load(std::memory_order_acquire);
    const uint32_t gen = g.port_gen.load(std::memory_order_acquire);
    const uint64_t now = now_us();
    if (epoch != g.watch_seen_epoch) {
        g.watch_seen_epoch = epoch;
        g.watch_active = true;
        g.watch_start_us = now;
        g.watch_seq = seq;
        g.watch_gen = gen;
        return;
    }
    if (!g.watch_active) return;
    if (seq != g.watch_seq || gen != g.watch_gen) {
        g.watch_active = false;
        return;
    }
    if (now >= g.watch_start_us && (now - g.watch_start_us) >= 150000ull) {
        g.watch_active = false;
        if (g.port_gen.load(std::memory_order_acquire) != g.watch_gen) return;
        const int stuck = g.live_port.exchange(-1, std::memory_order_acq_rel);
        const uint32_t trip = g.watch_trips.fetch_add(1u, std::memory_order_relaxed) + 1u;
        logf("audio: output thread stalled >= 150 ms after resume; releasing port %d to recover (trip #%u)",
             stuck, (unsigned)trip);
        if (stuck >= 0) sceAudioOutReleasePort(stuck);
        g.resumed.store(true, std::memory_order_release);
    }
}
void audio_policy_set(bool fade, bool retry) { fade_on = fade; retry_on = retry; }

bool audio_set_source(AudioSource fn, AudioFill fill, AudioTarget target) {
    g.source = fn;
    g.fill = fill;
    g.target_fn = target;
    return true;
}

size_t audio_write(const int16_t* in, size_t frames) {
    if (!g.open) return 0;
    uint32_t h = g.head.load(std::memory_order_relaxed);
    uint32_t t = g.tail.load(std::memory_order_acquire);
    uint32_t cap = g.mask + 1;
    uint32_t freef = cap - (h - t);
    size_t n = frames < freef ? frames : freef;
    for (size_t i = 0; i < n; i++) {
        uint32_t idx = (h + (uint32_t)i) & g.mask;
        g.ring[2 * idx] = in[2 * i];
        g.ring[2 * idx + 1] = in[2 * i + 1];
    }
    g.head.store(h + (uint32_t)n, std::memory_order_release);
    g.frames_in.fetch_add(n, std::memory_order_relaxed);
    if (n) g.armed.store(true, std::memory_order_relaxed);
    if (n < frames) g.overruns.fetch_add(1, std::memory_order_relaxed);
    return n;
}

size_t audio_free_frames() {
    if (!g.open) return 0;
    return (g.mask + 1) - (g.head.load(std::memory_order_relaxed) - g.tail.load(std::memory_order_acquire));
}
size_t audio_queued_frames() {
    if (!g.open) return 0;
    return g.head.load(std::memory_order_acquire) - g.tail.load(std::memory_order_acquire);
}
void audio_set_volume(float v) {
    if (v < 0.f) v = 0.f;
    if (v > 1.f) v = 1.f;
    g.volume_q16.store((uint32_t)(v * 65536.f), std::memory_order_relaxed);
}
void audio_set_paused(bool paused) { g.paused.store(paused, std::memory_order_release); }

AudioStats audio_stats() {
    AudioStats s = g.st_static;
    s.periods_out = g.periods.load(std::memory_order_relaxed);
    s.frames_in = g.frames_in.load(std::memory_order_relaxed);
    s.frames_out = g.frames_out.load(std::memory_order_relaxed);
    s.underruns = g.underruns.load(std::memory_order_relaxed);
    s.underrun_frames = g.underrun_frames.load(std::memory_order_relaxed);
    s.overruns = g.overruns.load(std::memory_order_relaxed);
    s.output_errors = g.out_errors.load(std::memory_order_relaxed);
    s.max_output_us = g.max_out_us.load(std::memory_order_relaxed);
    s.port_reopens = g.reopens.load(std::memory_order_relaxed);
    s.port_reopen_failures = g.reopen_failures.load(std::memory_order_relaxed);
    s.late_periods = g.late_periods.load(std::memory_order_relaxed);
    s.fades = g.fades.load(std::memory_order_relaxed);
    s.rate_ppm = (int32_t)g.rate.ppm;   // written by the pump thread, read here for the log: a torn read is a wrong digit at worst
    return s;
}

}  // namespace plat
