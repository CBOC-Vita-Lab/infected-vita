// app_prof.h - measuring where the guest's core goes (developer keys of ux0:data/infected/config.txt, all off by default).
//
//   aot_prof=1           compile function marks into the AOT code (its own cache file, aot_cache_prof_v1.bin; the normal cache is
//                        not touched) and sample them from core 3. [gprof] lines in log.txt, raw totals in ux0:data/infected/gprof.txt.
//   aot_prof_spike_ms=18    a frame longer than this is a spike frame      aot_prof_period_us=500  sampler period
//   aot_prof_top=20         entries a [gprof] list                         aot_prof_cum_s=30       cumulative tables, 0 = never
//   aot_prof_from_s=0       totals start again this long after the game starts (leave out menus and loading)
//   aot_prof_dump_s=0       write gprof.txt this long after the game starts (it is also written on a clean quit)
//   core0_stats=1        a [core0] line a second: decode, ATRAC waits, SAS, HLE calls, switches, wake lateness
//   hle_prof=N           a [hleprof] line a second: the N system calls that cost the most time
//
// Read the results with vita/tools/gprof_report.py.
#pragma once

#include <cstdint>
#include <string_view>

#include "psprecomp/runtime.hpp"
#if defined(INFECTED_AOT_ONLY)
#include "psprecomp/arm_aot.hpp"
#endif

namespace app::prof {

#if defined(INFECTED_AOT_ONLY)
// Before compile_or_load(): with aot_prof, turns the function marks on and moves the cache to its own file.
void aot_options(psprecomp::arm_aot::AotCompileOptions& opts);
// Before the game runs: starts the sampler if aot_prof is on.
void sampler_start(const psprecomp::arm_aot::AotProgram& program);
#endif
// hle_prof: installs the timing hooks around every import, calling `inner` first. False (nothing installed) when the key is off.
bool install_hle_hooks(psprecomp::RuntimePreImportHook inner);
void remove_hle_hooks();
// The once-a-second [core0] and [hleprof] lines and the timed dump. Call after install_system(); does nothing when all keys are off.
void install(psprecomp::Runtime& runtime);
// After the game has stopped: final tables, gprof.txt, the sampler joined.
void finish();

}  // namespace app::prof
