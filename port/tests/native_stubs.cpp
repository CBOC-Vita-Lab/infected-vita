// What infected_native.cpp refers to in the engine and this test does not use: the hook tables and the guest memory class.
#include "psprecomp/arm_aot.hpp"
#include "psprecomp/exec.hpp"

std::uint8_t *g_ram = nullptr;

namespace psprecomp::arm_aot {
void set_native_block_fn(unsigned, NativeBlockFn) noexcept {}
NativeBlockStats native_block_stats(unsigned) noexcept { return {}; }
} // namespace psprecomp::arm_aot
