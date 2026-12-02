#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Opt-in PS Vita diagnostics configured via ux0:data/infected/config.txt (or process env):
//   tstat=1   : zero-hook 1 kHz thread-state / corebusy / LW-mutex lock-namer on Core 3 (prio 190 / 0x1000011E)
//   sampler=1 : 1 ms ForVM PC/LR sampling profiler writing ux0:data/infected/sampler.bin
// Both are off by default so normal play incurs zero threads, zero hooks, and zero overhead.
void infected_diag_init(void);
void infected_diag_shutdown(void);

// Optional explicit thread name hint (not required for zero-hook thread discovery).
void infected_diag_note_thread(int tid, const char* name);

// Zero-malloc crash stack walker using sceKernelGetThreadInfo stack bounds and raw sceIo writes of
// Thumb return addresses ((w & 1) && text_lo <= w < text_hi) to ux0:data/infected/crash.txt.
void infected_dump_crash_backtrace(const char* why);

#ifdef __cplusplus
}

namespace app::diag {
inline void init() { infected_diag_init(); }
inline void shutdown() { infected_diag_shutdown(); }
inline void note_thread(int tid, const char* name) { infected_diag_note_thread(tid, name); }
inline void dump_crash_backtrace(const char* why) { infected_dump_crash_backtrace(why); }
}  // namespace app::diag
#endif
