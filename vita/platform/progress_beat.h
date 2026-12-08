// progress_beat.h - "last checkpoint" markers for the freeze watchdog (docs/MOVIE-FREEZE.md).
//
// A beat is three atomics: how many times the point was passed, the label of the last state ("io-write", "audio-out", "swap"...)
// and when. A thread sets the label BEFORE a call that can block and again after it returns; when the process stops, the
// watchdog's snapshot shows, per beat, the label it stuck on and how long ago that was. One relaxed store pair and a clock read
// (about 0.3 us); never a lock, never an allocation. Labels are string literals (the snapshot reads the pointer from another thread).
#pragma once

#include <atomic>
#include <cstdint>

#include "platform.h"

namespace plat {

enum BeatId : int {
    kBeatLogWriter = 0,   // plat-log: drain / io-write / sleep
    kBeatAudio,           // plat-audio: audio-out (inside sceAudioOutOutput) / audio-done
    kBeatGlSwap,          // GL thread: swap (inside vglSwapBuffers) / swapped
    kBeatMovieHw,         // movie-decode (hardware backend): avcdec / dmac / copy-out / idle
    kBeatCount
};

struct BeatSlot {
    std::atomic<uint64_t> n{0};
    std::atomic<const char*> what{"-"};
    std::atomic<uint64_t> t_us{0};
};

inline BeatSlot g_beats[kBeatCount];

inline void beat(BeatId id, const char* what) {
    BeatSlot& b = g_beats[id];
    b.what.store(what, std::memory_order_relaxed);
    b.t_us.store(now_us(), std::memory_order_relaxed);
    b.n.fetch_add(1, std::memory_order_relaxed);
}

inline const char* beat_name(int id) {
    static const char* const names[kBeatCount] = {"log-writer", "audio-pump", "gl-swap", "movie-hw"};
    return id >= 0 && id < kBeatCount ? names[id] : "?";
}

}  // namespace plat
