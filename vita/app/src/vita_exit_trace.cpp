// vita_exit_trace.cpp: Trace unexpected process exits (sceKernelExitProcess, abort, __assert_func, exit).
//
// Link with:
//   -Wl,--wrap,sceKernelExitProcess -Wl,--wrap,abort -Wl,--wrap,__assert_func -Wl,--wrap,exit
//
// Whenever an exit occurs without infected_mark_clean_exit() having been called (or on abort / __assert_func),
// logs the caller return address alongside a known anchor symbol and flushes the platform log before forwarding
// to __real_*. A re-entrancy guard prevents recursive logging if logging itself triggers an exit.
#if defined(__vita__)

#include "platform.h"

#include <atomic>
#include <cstdarg>

namespace {

std::atomic<bool> g_clean_exit{false};
std::atomic<bool> g_in_exit_trace{false};

void log_exit_trace(const char* what, const void* caller, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

}  // namespace

extern "C" void infected_mark_clean_exit(void) {
    g_clean_exit.store(true, std::memory_order_release);
}

namespace {

void log_exit_trace(const char* what, const void* caller, const char* fmt, ...) {
    if (g_in_exit_trace.exchange(true, std::memory_order_acq_rel)) return;
    char detail[256];
    detail[0] = '\0';
    if (fmt && *fmt) {
        va_list ap;
        va_start(ap, fmt);
        // Uses vsnprintf via plat::logf formatting; keep %z out of all Vita printf strings.
        // Build detail first so a single plat::logf line carries the caller + anchor + detail.
        int n = __builtin_vsnprintf(detail, sizeof(detail), fmt, ap);
        va_end(ap);
        if (n < 0) detail[0] = '\0';
    }
    plat::logf("FATAL exit-trace %s from %p (ref %p)%s",
               what,
               caller,
               reinterpret_cast<const void*>(&infected_mark_clean_exit),
               detail);
    plat::log_flush();
}

}  // namespace

extern "C" {

int __real_sceKernelExitProcess(int res);
[[noreturn]] void __real_abort(void);
[[noreturn]] void __real___assert_func(const char* file, int line, const char* func, const char* expr);
[[noreturn]] void __real_exit(int status);

int __wrap_sceKernelExitProcess(int res) {
    if (!g_clean_exit.load(std::memory_order_acquire)) {
        log_exit_trace("sceKernelExitProcess", __builtin_return_address(0), " res=0x%08X", static_cast<unsigned>(res));
    }
    return __real_sceKernelExitProcess(res);
}

void __wrap_abort(void) {
    log_exit_trace("abort", __builtin_return_address(0), nullptr);
    __real_abort();
}

void __wrap___assert_func(const char* file, int line, const char* func, const char* expr) {
    log_exit_trace("assert",
                   __builtin_return_address(0),
                   ": %s:%d %s: %s",
                   file ? file : "?",
                   line,
                   func ? func : "?",
                   expr ? expr : "?");
    __real___assert_func(file, line, func, expr);
}

void __wrap_exit(int status) {
    if (!g_clean_exit.load(std::memory_order_acquire)) {
        log_exit_trace("exit", __builtin_return_address(0), " status=%d", status);
    }
    __real_exit(status);
}

}  // extern "C"

#else  // !__vita__

extern "C" void infected_mark_clean_exit(void) {}

#endif
