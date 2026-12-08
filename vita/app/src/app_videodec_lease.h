// app_videodec_lease.h - one user of SceVideodec at a time.
//
// The hardware H.264 decoder takes one library initialisation and one decoder (numOfStreams = 1). Two parts of the app want it: the
// HD replacement movies (app_hd_movie.cpp) and the decoder of the game's own movies (app_movie_hwdec.cpp). Whoever sets the library
// up holds the lease until it has torn it down again; the other one gets "busy" and does without for that movie (the HD movie shows
// the original picture, the original movie is decoded by FFmpeg). Nothing blocks: acquiring never waits.
#pragma once

#include <atomic>

namespace app {

enum class VideodecOwner : int { None = 0, HdMovie = 1, GameMovie = 2 };

inline std::atomic<int>& videodec_lease_state() {
    static std::atomic<int> state{0};
    return state;
}

// True when `who` holds the lease afterwards (it may already have had it).
inline bool videodec_lease_acquire(VideodecOwner who) {
    int expected = static_cast<int>(VideodecOwner::None);
    if (videodec_lease_state().compare_exchange_strong(expected, static_cast<int>(who))) return true;
    return expected == static_cast<int>(who);
}

// No-op unless `who` is the holder.
inline void videodec_lease_release(VideodecOwner who) {
    int expected = static_cast<int>(who);
    videodec_lease_state().compare_exchange_strong(expected, static_cast<int>(VideodecOwner::None));
}

}  // namespace app
