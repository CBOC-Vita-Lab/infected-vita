// app_movie_hwdec.h - the PS Vita's hardware H.264 decoder (SceAvcdec) for the game's own movies (docs/HWDEC.md).
//
// PSP movies (PSMF / PMF: H.264 + ATRAC3plus) are decoded by the framework's AvcDecoder, with FFmpeg in software. This registers
// a hardware backend with it (movie/avc_decoder.hpp, set_hw_avc_factory); AvcDecoder tries it first for every movie and falls
// back to FFmpeg on anything it cannot do. config.txt: movie_hwdec=0 turns it off (default 0 / off), movie_hwdec_chroma=vu flips the chroma plane
// order the decoder is assumed to write (the first movie of a session finds the right one by itself, see the self-check in AvcDecoder).
#pragma once

namespace app {

// Registers the backend. Cheap: the decoder module is loaded and its memory taken when a movie's first access unit arrives.
void movie_hwdec_install();

}  // namespace app
