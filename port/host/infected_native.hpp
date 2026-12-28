#pragma once
// Native replacements of the hottest loops of the game's code (ULUS-10054 1.02), for the on-Vita AOT compiler.
//
// Each one is a block accelerator (psprecomp::arm_aot::AotBlockHook): at the head of a guest loop it runs iterations ahead
// with NEON or plain C++ and leaves the last one to the compiled original, so every register and every VFPU lane the loop
// leaves behind is the original's own. Results are bit-identical to the original; a function whose code does not have the
// expected hash, or a call that does not meet a precondition, runs the original.
#include <cstdint>
#include <functional>
#include <string>

#include "psprecomp/arm_aot.hpp"
#include "psprecomp/guest_memory.hpp"

namespace infected::native {

enum Slot : unsigned { kOutcode, kSkin, kPalette, kSprites, kCollision, kSlotCount };

// The block functions, for the test (port/tests/native_kernels_test.cpp). Return values: psprecomp::arm_aot::NativeBlockFn.
std::uint32_t outcode_block(psprecomp::AllegrexContext &ctx);     // 0x089363A4: clip outcodes of a strip's vertices
std::uint32_t skin_block(psprecomp::AllegrexContext &ctx);        // 0x08922980: 4-bone skinning of position and normal
std::uint32_t palette_block(psprecomp::AllegrexContext &ctx);     // 0x089207C8: bone palette = pose x inverse bind matrix
std::uint32_t sprites_block(psprecomp::AllegrexContext &ctx);     // 0x089A57D4: sprite vertices from float to 16 bits
std::uint32_t collision_block(psprecomp::AllegrexContext &ctx);   // 0x08911EA0: segment against a mesh's tree, up to a hit

// Adds the hooks to `opts`. Call after the executable is loaded and relocated and before AotProgram::compile_or_load.
// `enabled(key)` answers for the switches native_fns (all), native_outcode, native_skin, native_matrix, native_sprites and
// native_collision. A switch that is off leaves the function as it was compiled before (and so changes the cache key).
void install(const psprecomp::GuestMemory &memory, psprecomp::arm_aot::AotCompileOptions &opts,
             const std::function<bool(const char *key)> &enabled, const std::function<void(const std::string &)> &log);

// "outcode 123/4 skin ..." : calls handled / left to the original since the start; empty when nothing is installed.
std::string stats();

} // namespace infected::native
