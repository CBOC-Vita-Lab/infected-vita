// platform/vita/platform_vita.cpp - PS Vita implementation of platform/platform.h (core, files, threads, clocks, memory, pad).
// Audio lives in audio_vita.cpp, GL in gl_vita.cpp. All SDK signatures used here were checked against
// $VITASDK/arm-vita-eabi/include (see LOG.md); anything not checkable offline is marked UNVERIFIED.
#include "../platform.h"
#include "../progress_beat.h"
#include "../file_replace.h"
#include "../log_queue.h"
#include "../power_events.h"
#include "../retry.h"
#include "../tb_spinlock.h"

#include <atomic>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/appmgr.h>
#include <psp2/apputil.h>
#include <psp2/ctrl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/modulemgr.h>
#include <taihen.h>
#include <psp2/power.h>
#include <psp2/system_param.h>
#include <psp2/touch.h>

namespace plat {

static const char kDataRoot[] = "ux0:data/infected/";
static const char kUmaDataRoot[] = "uma0:data/infected/";
static const char kAppRoot[] = "app0:";

// ------------------------------------------------------------------------------------------------ small helpers
static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// User thread priorities: 0x10000100 is "default" (maps to 160); +-32 around it is the accepted window in Vita3K.
static int prio_abs(int rel) { return 0x10000100 + clampi(rel, -32, 31); }
static const int kCpu3Mask = 0x80000;   // CPU 0..2 are 0x10000 << n (SCE_KERNEL_CPU_MASK_USER_n); CPU 3 follows the same pattern
static std::atomic<int> g_core3_state{-1}; // -1: not probed yet, 0: no, 1: usable
static bool g_core3_allowed = true;
static bool g_core3_unlock_allowed = true;
static SceUID g_core3_module = -1;        // infected_core3.skprx while this application has it loaded
static bool g_core3_wrote_pending = false;
static int core_mask(int core);

// Starts a thread on the CPU 3 mask and reads back where it ran, its affinity mask (0x80000), plus a ~2 ms
// busy-spin share check to verify Core 3 actually executes work rather than getting scheduled once and starved.
static std::atomic<int> g_probe_cpu{-1};
static std::atomic<int> g_probe_mask{0};
static std::atomic<uint64_t> g_probe_rate_per_ms{0};

static uint64_t spin_chunk_rate_per_ms(uint32_t duration_us) {
    const uint64_t t0 = now_us();
    uint64_t iters = 0;
    uint64_t now = t0;
    do {
        uint32_t n = 100000;
        asm volatile(".balign 8\n1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
        iters += 100000;
        now = now_us();
    } while (now - t0 < duration_us);
    const uint64_t dt = now - t0;
    return dt > 0 ? (iters * 1000ull) / dt : 0;
}

static SceUID g_unreaped_probe = -1;

static int core3_probe_main(SceSize, void*) {
    const SceUID self = sceKernelGetThreadId();
    const int cpu = (int)sceKernelGetCpuId();
    const int mask = sceKernelGetThreadCpuAffinityMask(self);
    g_probe_cpu.store(cpu, std::memory_order_release);
    g_probe_mask.store(mask, std::memory_order_release);
    if (cpu == 3 && mask == kCpu3Mask) {
        g_probe_rate_per_ms.store(spin_chunk_rate_per_ms(2000), std::memory_order_release);
    }
    return 0;
}
static bool core3_probe_once() {
    if (g_unreaped_probe >= 0) {
        SceUInt no_wait = 0;
        if (sceKernelWaitThreadEnd(g_unreaped_probe, nullptr, &no_wait) < 0 ||
            sceKernelDeleteThread(g_unreaped_probe) < 0) return false;
        g_unreaped_probe = -1;
    }
    g_probe_cpu.store(-1, std::memory_order_relaxed);
    g_probe_mask.store(0, std::memory_order_relaxed);
    g_probe_rate_per_ms.store(0, std::memory_order_relaxed);
    SceUID id = sceKernelCreateThread("core3-probe", core3_probe_main, prio_abs(0), 0x4000, 0, kCpu3Mask, nullptr);
    if (id < 0) {
        logf("core3: a thread on the CPU 3 mask is refused (0x%08X): the fourth core is reserved for the system here", (unsigned)id);
        return false;
    }
    int rc = sceKernelStartThread(id, 0, nullptr);
    int ok = 0;
    if (rc >= 0) {
        int stat = 0;
        SceUInt timeout = 500000;
        if (sceKernelWaitThreadEnd(id, &stat, &timeout) >= 0) ok = 1;
    }
    if (rc >= 0 && !ok) {
        // Demote priority to lowest (191) and move off Core 3 to Core 2 before cleanup so it never starves Core 3.
        sceKernelChangeThreadPriority(id, 191);
        sceKernelChangeThreadCpuAffinityMask(id, SCE_KERNEL_CPU_MASK_USER_2);
        int stat = 0;
        SceUInt grace = 50000;
        if (sceKernelWaitThreadEnd(id, &stat, &grace) >= 0) {
            sceKernelDeleteThread(id);
        } else {
            g_unreaped_probe = id;
        }
    } else {
        sceKernelDeleteThread(id);
    }
    const int cpu = g_probe_cpu.load(std::memory_order_acquire);
    const int mask = g_probe_mask.load(std::memory_order_acquire);
    int spin_share_permille = 0;
    if (ok && cpu == 3 && mask == kCpu3Mask) {
        const uint64_t base_rate = spin_chunk_rate_per_ms(1000);
        const uint64_t probe_rate = g_probe_rate_per_ms.load(std::memory_order_acquire);
        spin_share_permille = base_rate > 0 ? (int)((probe_rate * 1000ull + base_rate / 2) / base_rate) : 1000;
        if (spin_share_permille > 1000) spin_share_permille = 1000;
    }
    const bool usable = ok && cpu == 3 && mask == kCpu3Mask && spin_share_permille >= 200;
    logf("core3: probe thread ran on CPU %d (mask=0x%X, start rc=0x%08X, spin_share=%d/1000): %s", cpu, (unsigned)mask,
         (unsigned)rc, spin_share_permille, usable ? "the fourth core is usable" : "not usable, helper threads stay on core 2");
    return usable;
}

// One probe can miss for a moment (the thread placed elsewhere, a slow start): it is tried up to g_core3_retries times,
// 25 ms apart (up to 500 ms bounded max under heavy boot contention), and the number of tries is logged.
static int g_core3_retries = 20;
static int g_core3_tries = 0;
static bool core3_probe() {
    int tried = 0;
    const int won = retry_probe(g_core3_retries < 1 ? 1 : g_core3_retries, [](int) { return core3_probe_once(); },
                                [](int n) { logf("core3: probe try %d failed, trying again", n); sceKernelDelayThread(25000); }, &tried);
    g_core3_tries = tried;
    if (tried > 1) logf("core3: probe %s after %d tries", won ? "worked" : "did not work", tried);
    return won != 0;
}

// The package's own kernel module (vita/core3/core3.c) that lets the CPU 3 mask through: loaded from app0: through taiHEN, which every
// HENkaku/Ensō console has, so nothing has to be installed. It starts only on firmware 3.60 to 3.74 (it checks the real version itself)
// and is unloaded by shutdown(). A console that already allows core 3 (CapUnlocker installed) never loads it.
// A start that loads the module leaves core3_unlock.pending in the data folder until the fourth core has been seen working; a start that
// finds the file (the previous one never got that far) does not load the module again, so a console the module upsets keeps starting.
// Deleting the file tries again.
static const char kCore3Pending[] = "core3_unlock.pending";
static bool core3_unlock() {
    if (file_exists(Root::Data, kCore3Pending)) {
        logf("core3: %s is there (an earlier start loaded the core-3 module and did not finish): not loading it", kCore3Pending);
        return false;
    }
    // The module patches one firmware build's code: it is only offered to the systems it was made for (3.60-3.74, which the
    // module checks again itself). Anything else (another firmware, or an emulator that answers with nothing) is left alone.
    SceKernelSystemSwVersion version;
    memset(&version, 0, sizeof(version));
    version.size = sizeof(version);
    const int vrc = sceKernelGetSystemSwVersion(&version);
    version.versionString[sizeof(version.versionString) - 1] = '\0';
    if (vrc < 0 || version.version < 0x03600000u || version.version >= 0x03750000u) {
        logf("core3: system software 0x%08X (rc 0x%08X) is not one the core-3 module is made for: not loading it",
             (unsigned)version.version, (unsigned)vrc);
        return false;
    }
    logf("core3: system software %s (0x%08X)", version.versionString, (unsigned)version.version);
    g_core3_wrote_pending = file_write_all(Root::Data, kCore3Pending, "1\n", 2);
    // The kernel cannot see app0: (a mount of this process only: 23 Oct console, 0x80010013), so the module is loaded from the
    // application's real folder, ux0:app/<title id>/.
    char title[16] = {0};
    char path[96];
    SceIoStat st;
    if (sceAppMgrAppParamGetString(0, 12, title, sizeof(title)) >= 0 && title[0] != '\0') {
        snprintf(path, sizeof(path), "ux0:app/%s/module/infected_core3.skprx", title);
        if (sceIoGetstat(path, &st) < 0) snprintf(path, sizeof(path), "app0:module/infected_core3.skprx");
    } else {
        snprintf(path, sizeof(path), "app0:module/infected_core3.skprx");
    }
    logf("core3: loading %s", path);
    const SceUID id = taiLoadStartKernelModule(path, 0, nullptr, 0);
    if (id < 0) {
        logf("core3: the package's core-3 module did not start (0x%08X): helper threads stay on core 2", (unsigned)id);
        return false;
    }
    g_core3_module = id;
    logf("core3: the package's core-3 module is loaded (id 0x%08X)", (unsigned)id);
    return true;
}

static void core3_release() {
    if (g_core3_module < 0) return;
    int status = 0;
    const int rc = taiStopUnloadKernelModule(g_core3_module, 0, nullptr, 0, nullptr, &status);
    logf("core3: the package's core-3 module is unloaded (rc 0x%08X)", (unsigned)rc);
    g_core3_module = -1;
}

void core3_allow(bool allowed) { g_core3_allowed = allowed; }
void core3_unlock_allow(bool allowed) { g_core3_unlock_allowed = allowed; }
bool core3_usable() {
    if (!g_core3_allowed) return false;
    if (g_core3_state < 0) {
        bool usable = core3_probe();
        if (!usable && g_core3_unlock_allowed && core3_unlock()) {
            usable = core3_probe();
            if (!usable) core3_release();   // loaded but the mask is still refused: nothing gained, nothing left behind
        }
        // This start loaded the module and lived through the probe: the next one may load it again. (A file an earlier start left
        // behind stays: core3_unlock() saw it and loaded nothing.)
        if (g_core3_wrote_pending) {
            file_remove(Root::Data, kCore3Pending);
            g_core3_wrote_pending = false;
        }
        g_core3_state = usable ? 1 : 0;
    }
    return g_core3_state == 1;
}
int helper_core() { return core3_usable() ? 3 : 2; }
void core3_retry_set(int attempts) { g_core3_retries = attempts < 1 ? 1 : (attempts > 20 ? 20 : attempts); }

// Threads that were started for core 3: after a lost core (resume) or three late periods they are moved to core 2.
static const int kMaxHelpers = 12;
static Thread* g_helpers[kMaxHelpers];
static std::atomic<int> g_helpers_lock{0};
static void helpers_lock() { while (g_helpers_lock.exchange(1, std::memory_order_acquire)) sceKernelDelayThread(50); }
static void helpers_unlock() { g_helpers_lock.store(0, std::memory_order_release); }
static std::atomic<uint32_t> g_c3_late{0}, g_c3_moved{0};
static bool g_c3_watch = true;
Core3Stats core3_stats() {
    Core3Stats c;
    c.probe_tries = g_core3_tries;
    c.late_periods = g_c3_late.load();
    c.threads_moved = g_c3_moved.load();
    return c;
}
void core3_watch_set(bool on) { g_c3_watch = on; }
bool core3_watch_on() { return g_c3_watch; }

bool core3_period(const char* who, uint64_t gap_us, uint64_t period_us) {
    // thread_local would be one more thing to get wrong on this C library: the caller (the pump) is the only user per name
    static LateCounter counter;
    if (!g_c3_watch || sceKernelGetCpuId() != 3) { counter.in_a_row = 0; return false; }
    const bool late = period_is_late(gap_us, period_us, 3, 1500000);
    if (late) {
        const uint32_t n = ++g_c3_late;
        if (n <= 20 || n % 100 == 0)
            logf("core3 watchdog: %s missed its deadline: a period of %u us took %u us (late period %u, %d in a row)", who, (unsigned)period_us,
                 (unsigned)gap_us, (unsigned)n, counter.in_a_row + 1);
    }
    const bool move = counter.note(late, 3);
    if (move) {
        counter.in_a_row = 0;
        g_c3_moved++;
        logf("core3 watchdog: %s moves to core 2 (three late periods in a row)", who);
    }
    return move;
}

static int core_mask(int core) {
    if (core == 3) return core3_usable() ? kCpu3Mask : SCE_KERNEL_CPU_MASK_USER_2;
    return (core >= 0 && core <= 2) ? (SCE_KERNEL_CPU_MASK_USER_0 << core) : SCE_KERNEL_CPU_MASK_USER_ALL;
}

Kind kind() { return Kind::Vita; }
const char* name() { return "vita"; }

// Fast monotonic clock: sceKernelGetProcessTimeLow() with lock-free read-mostly 64-bit anchor,
// synced from sceKernelGetProcessTimeWide() on init() and resume.
// Only advances the shared anchor every kAnchorAdvanceUs (~33.5 s) so concurrent readers across
// all 4 cores stay in L1 shared state without ldrexd/strexd cache-line bouncing.
constexpr uint32_t kAnchorAdvanceUs = 1u << 25;
alignas(64) static std::atomic<uint64_t> g_clock_last{0};
alignas(64) static std::atomic<uint32_t> g_reseed_req{0};
static std::atomic<uint32_t> g_reseed_done{0};
static std::atomic<bool> g_shutting_down{false};
extern "C" void infected_fastclock_note_resume(void) __attribute__((weak));

static uint64_t clock_sync_wide() {
    const uint64_t wide = sceKernelGetProcessTimeWide();
    uint64_t prev = g_clock_last.load(std::memory_order_relaxed);
    while (wide > prev &&
           !g_clock_last.compare_exchange_weak(prev, wide, std::memory_order_acq_rel, std::memory_order_relaxed)) {
    }
    return wide > prev ? wide : prev;
}

uint64_t now_us() {
    const uint32_t req = g_reseed_req.load(std::memory_order_acquire);
    if (__builtin_expect(req != g_reseed_done.load(std::memory_order_acquire), 0)) {
        const uint64_t wide = clock_sync_wide();
        uint32_t done = g_reseed_done.load(std::memory_order_relaxed);
        while (static_cast<int32_t>(req - done) > 0 &&
               !g_reseed_done.compare_exchange_weak(done, req, std::memory_order_release, std::memory_order_relaxed)) {
        }
        return wide;
    }
    const uint64_t last = g_clock_last.load(std::memory_order_acquire);
    if (__builtin_expect(last == 0, 0)) {
        return clock_sync_wide();
    }
    const uint32_t low = sceKernelGetProcessTimeLow();
    const uint32_t diff = low - (uint32_t)last;
    if (__builtin_expect(diff < kAnchorAdvanceUs, 1)) {
        return last + diff;
    }
    if (__builtin_expect(diff < 0x80000000u, 1)) {
        const uint64_t cand = last + diff;
        uint64_t prev = last;
        while (cand > prev &&
               !g_clock_last.compare_exchange_weak(prev, cand, std::memory_order_acq_rel, std::memory_order_relaxed)) {
        }
        return cand > prev ? cand : prev;
    }
    const uint32_t behind = (uint32_t)last - low;
    if (__builtin_expect(behind < 2000000u, 1)) {
        return last;
    }
    return clock_sync_wide();
}
void sleep_us(uint32_t us) { sceKernelDelayThread(us); }
void yield() { sceKernelDelayThread(1); }  // UNVERIFIED: whether DelayThread(0) yields on Vita; 1 us is the safe spelling

// ------------------------------------------------------------------------------------------------ logging
namespace {
SceUID g_log_fd = -1;
bool g_log_sync = false;
char g_log_path[512] = "";
// log.txt is capped per run: after kLogCapBytes one line says so and the file stops growing. The run before is kept as log.1.txt (see init()).
constexpr uint64_t kLogCapBytes = 8u * 1024u * 1024u;
uint64_t g_log_bytes = 0;
bool g_log_capped = false;
SceKernelLwMutexWork g_log_mtx;
bool g_log_mtx_ok = false;
uint64_t g_t0 = 0;
}  // namespace

static void log_lock() { if (g_log_mtx_ok) sceKernelLockLwMutex(&g_log_mtx, 1, nullptr); }
static void log_unlock() { if (g_log_mtx_ok) sceKernelUnlockLwMutex(&g_log_mtx, 1); }

// Push the log to the file. sceIoSyncByFd is a no-op in Vita3K (unimplemented import) and the emulator keeps written data in a host
// buffer until the descriptor is closed, so the flush is "close and reopen for append", which is also correct on the device
// (one sceIoClose + sceIoOpen is sub-millisecond; it is only done once per [stat] line unless log_sync is set).
static void log_flush_locked() {
    const bool closing = g_shutting_down.load(std::memory_order_acquire);
    if (g_log_fd < 0 && g_log_path[0] && !closing) {
        g_log_fd = sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    }
    if (g_log_fd < 0) return;
    sceIoSyncByFd(g_log_fd, 0);
    if (g_log_path[0] && !closing) {
        sceIoClose(g_log_fd);
        g_log_fd = sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    }
}

// Writes straight to the file under the log lock (the synchronous path: before the writer thread starts, in log_sync mode, and
// for what the writer takes from the queue).
static void log_write_direct(const char* text, size_t len) {
    log_lock();
    const bool closing = g_shutting_down.load(std::memory_order_acquire);
    if (g_log_capped || (closing && g_log_fd < 0)) { log_unlock(); return; }
    if (g_log_bytes + len > kLogCapBytes) {
        static const char kCapped[] = "[log] log capped at 8 MiB: later lines are not written to this file (the run before is in log.1.txt)\n";
        text = kCapped;
        len = sizeof(kCapped) - 1;
        g_log_capped = true;
    }
    g_log_bytes += len;
    if (g_log_fd < 0 && g_log_path[0] && !closing) {
        g_log_fd = sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    }
    if (g_log_fd >= 0) {
        beat(kBeatLogWriter, "io-write");   // a write that never returns leaves this label (and its age) in the freeze snapshot
        if (sceIoWrite(g_log_fd, text, len) < 0 && g_log_path[0] && !closing) {
            sceIoClose(g_log_fd);
            g_log_fd = sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
            if (g_log_fd >= 0) sceIoWrite(g_log_fd, text, len);
        }
        if (g_log_sync) log_flush_locked();
    }
    log_unlock();
}

static void log_mirror(const char* text, size_t len) {
    // sceClibPrintf has a small internal buffer; the file is the authoritative record
    char tmp[256];
    size_t n = len < sizeof(tmp) - 1 ? len : sizeof(tmp) - 1;
    memcpy(tmp, text, n);
    tmp[n] = 0;
    sceClibPrintf("%s", tmp);
}

// ---- the queue and its writer thread
static LogQueue g_logq;
static std::atomic<bool> g_log_async{false};
static std::atomic<bool> g_log_writer_run{false};
static std::atomic<uint32_t> g_log_max_depth{0};
static Thread* g_log_writer = nullptr;
static SceKernelLwMutexWork g_drain_mtx;   // one consumer at a time: the writer thread, or a caller of log_flush / log_async_stop
static bool g_drain_mtx_ok = false;

// Takes what is queued and writes it to the file in as few calls as it can. Returns the lines taken.
static uint32_t log_drain() {
    if (!g_logq.ready()) return 0;
    static char stage[16 * 1024];
    static char line[LogQueue::kSlotBytes];
    if (g_drain_mtx_ok) sceKernelLockLwMutex(&g_drain_mtx, 1, nullptr);
    const uint32_t depth = g_logq.depth();
    if (depth > g_log_max_depth.load(std::memory_order_relaxed)) g_log_max_depth.store(depth, std::memory_order_relaxed);
    uint32_t taken = 0;
    size_t used = 0;
    size_t len = 0;
    while (g_logq.pop(line, &len)) {
        if (len > LogQueue::kSlotBytes) len = LogQueue::kSlotBytes;
        if (used + len > sizeof(stage)) {
            log_write_direct(stage, used);
            used = 0;
        }
        memcpy(stage + used, line, len);
        used += len;
        log_mirror(line, len);
        taken++;
    }
    const uint64_t lost = g_logq.take_dropped();
    if (lost) {
        char note[96];
        const int n = snprintf(note, sizeof(note), "[log] %llu line(s) dropped: the log queue was full\n", (unsigned long long)lost);
        if (n > 0) {
            const size_t nlen = (size_t)n >= sizeof(note) ? sizeof(note) - 1 : (size_t)n;
            if (used + nlen > sizeof(stage)) { log_write_direct(stage, used); used = 0; }
            memcpy(stage + used, note, nlen);
            used += nlen;
        }
    }
    if (used) log_write_direct(stage, used);
    if (g_drain_mtx_ok) sceKernelUnlockLwMutex(&g_drain_mtx, 1);
    return taken;
}

static std::atomic<bool> g_log_flush_req{false};

static void log_writer_main(void*) {
    while (g_log_writer_run.load(std::memory_order_acquire)) {
        const uint32_t taken = log_drain();
        if (g_log_flush_req.exchange(false, std::memory_order_acq_rel)) {
            beat(kBeatLogWriter, "drain");
            log_drain();
            log_lock();
            log_flush_locked();
            log_unlock();
        }
        beat(kBeatLogWriter, "sleep");
        if (taken == 0) sceKernelDelayThread(20000);
        else sceKernelDelayThread(2000);   // let more lines gather: one write for many
    }
}

bool log_async_start(int core) {
    if (g_log_async.load() || g_log_sync) return g_log_async.load();
    if (!g_log_mtx_ok) return false;
    if (!g_drain_mtx_ok &&
        (sceKernelCreateLwMutex(&g_drain_mtx, "plat-log-drain", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr) >= 0 ||
         sceKernelCreateLwMutex(&g_drain_mtx, "plat-log-drain", 0, 0, nullptr) >= 0)) {
        g_drain_mtx_ok = true;
    }
    if (!g_logq.ready() && !g_logq.init(256)) {
        logf("log: no memory for the log queue, lines are written by their callers");
        return false;
    }
    g_log_writer_run = true;
    ThreadDesc d;
    d.name = "plat-log";
    d.fn = log_writer_main;
    d.core = core == 0 ? 2 : core;   // never core 0: that is the guest
    d.priority = 28;                 // the least urgent of the platform's threads
    d.stack_bytes = 32 * 1024;
    g_log_writer = thread_start(d);
    if (!g_log_writer) {
        g_log_writer_run = false;
        logf("log: the log writer thread did not start, lines are written by their callers");
        return false;
    }
    g_log_async = true;
    logf("log: asynchronous, a queue of 256 lines drained by a writer thread on core %d (config.txt log_async=0 writes in the caller)", d.core);
    return true;
}

void log_async_stop() {
    if (!g_log_async.exchange(false)) return;
    g_log_writer_run = false;
    thread_join(g_log_writer);
    g_log_writer = nullptr;
    log_drain();
}

LogStats log_stats() {
    LogStats st;
    st.async = g_log_async.load();
    st.queued = g_logq.pushed();
    st.dropped = g_logq.dropped();
    st.max_depth = g_log_max_depth.load(std::memory_order_relaxed);
    return st;
}

void log_raw(const char* text, size_t len) {
    if (!len) return;
    if (g_log_async.load(std::memory_order_acquire) && !g_log_sync) {
        g_logq.push(text, len);   // false: full, counted, reported by the writer
        return;
    }
    log_write_direct(text, len);
    log_mirror(text, len);
}

void logf(const char* fmt, ...) {
    char line[1024];
    uint64_t t = now_us() - g_t0;
    int off = snprintf(line, sizeof(line), "[%4u.%03u c%d] ", (unsigned)(t / 1000000u), (unsigned)((t / 1000u) % 1000u),
                       (int)sceKernelGetCpuId());
    if (off < 0) off = 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line + off, sizeof(line) - off - 2, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    size_t len = (size_t)off + (size_t)n;
    if (len > sizeof(line) - 2) len = sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;
    log_raw(line, len);
}

void log_flush() {
    if (g_log_async.load(std::memory_order_acquire)) log_drain();
    log_lock();
    log_flush_locked();
    log_unlock();
}
void log_request_flush() {
    if (g_log_async.load(std::memory_order_acquire) && !g_log_sync) {
        g_log_flush_req.store(true, std::memory_order_release);
        return;
    }
    log_flush();
}
void log_set_sync(bool on) {
    g_log_sync = on;
    if (on && g_log_async.load(std::memory_order_acquire)) log_drain();   // set sync first so no new lines enter the queue while draining
}
const char* log_path() { return g_log_path; }

// Referenced by the debug vitaGL (built with -DsceClibPrintf=vgl_hook_printf): every vitaGL / vitaShaRK message ends up in the log.
extern "C" int vgl_hook_printf(const char* fmt, ...) {
    // GL errors ("file:line: function set GL_INVALID_...") can come once per draw: the first 64 are logged, then one line
    // per 4096 more, so a profile build with LOG_ERRORS still runs at speed.
    if (fmt != nullptr && fmt[0] == '%' && fmt[1] == 's' && fmt[2] == ':' && fmt[3] == '%' && fmt[4] == 'd') {
        static std::atomic<unsigned> errors{0};
        const unsigned seen = errors.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (seen > 64u) {
            if (seen % 4096u == 0u) plat::logf("[vgl] %u GL error messages so far (only the first 64 are logged)", seen);
            return 0;
        }
    }
    // DEBUG_GLSL_TRANSLATOR prints whole shader sources in one call (tens of KiB): probe the size, use the heap when needed.
    static const char kPrefix[] = "[vgl] ";
    constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    char small[1024];
    memcpy(small, kPrefix, kPrefixLen);
    char* buf = small;
    size_t cap = sizeof(small);
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(small + kPrefixLen, sizeof(small) - kPrefixLen, fmt, ap);
    va_end(ap);
    if (n >= (int)(sizeof(small) - kPrefixLen)) {
        char* big = (char*)malloc(kPrefixLen + (size_t)n + 1);
        if (big) {
            buf = big;
            cap = kPrefixLen + (size_t)n + 1;
            memcpy(big, kPrefix, kPrefixLen);
            vsnprintf(big + kPrefixLen, cap - kPrefixLen, fmt, ap2);
        } else {
            n = (int)(sizeof(small) - kPrefixLen) - 1;   // out of memory: keep the truncated head
        }
    }
    va_end(ap2);
    if (n < 0) { if (buf != small) free(buf); return n; }
    size_t total = kPrefixLen + (size_t)n;
    if (total > cap - 1) total = cap - 1;
    // Single atomic push so concurrent threads cannot interleave between "[vgl] " and the message body.
    plat::log_raw(buf, total);
    if (buf != small) free(buf);
    return n;
}

// ------------------------------------------------------------------------------------------------ paths and directories
bool path_resolve(Root r, const char* rel, char* out, size_t out_size) {
    const char* base = (r == Root::Data) ? kDataRoot : kAppRoot;
    if (!rel) rel = "";
    while (*rel == '/') rel++;
    int n = snprintf(out, out_size, "%s%s", base, rel);
    return n >= 0 && (size_t)n < out_size;
}

bool path_resolve_data_fallback(const char* rel, char* out, size_t out_cap) {
    if (!path_resolve(Root::Data, rel, out, out_cap)) return false;
    SceIoStat st;
    if (sceIoGetstat(out, &st) >= 0) return true;
    const char* clean = rel ? rel : "";
    while (*clean == '/') clean++;
    char uma[256];
    const int n = snprintf(uma, sizeof(uma), "%s%s", kUmaDataRoot, clean);
    if (n >= 0 && (size_t)n < sizeof(uma) && sceIoGetstat(uma, &st) >= 0) {
        if ((size_t)n >= out_cap) return false;
        memcpy(out, uma, (size_t)n + 1);
        return true;
    }
    return true;
}

static bool mkdir_full(const char* full) {
    // full = "dev:dir/dir/dir" ; create each component after the "dev:" prefix. Existing directories are fine.
    char tmp[256];
    size_t len = strlen(full);
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, full, len + 1);
    while (len > 0 && tmp[len - 1] == '/') tmp[--len] = 0;
    char* start = strchr(tmp, ':');
    start = start ? start + 1 : tmp;
    for (char* p = start; *p; p++) {
        if (*p == '/' && p != start) {
            *p = 0;
            sceIoMkdir(tmp, 0777);
            *p = '/';
        }
    }
    int rc = sceIoMkdir(tmp, 0777);
    if (rc >= 0) return true;
    SceIoStat st;
    return sceIoGetstat(tmp, &st) >= 0 && SCE_S_ISDIR(st.st_mode);
}

bool dir_make(Root r, const char* rel) {
    char full[256];
    if (!path_resolve(r, rel, full, sizeof(full))) return false;
    return mkdir_full(full);
}

bool file_exists(Root r, const char* rel) {
    char full[256];
    SceIoStat st;
    return path_resolve(r, rel, full, sizeof(full)) && sceIoGetstat(full, &st) >= 0;
}

bool file_remove(Root r, const char* rel) {
    char full[256];
    return path_resolve(r, rel, full, sizeof(full)) && sceIoRemove(full) >= 0;
}

int64_t file_size_of(Root r, const char* rel) {
    char full[256];
    SceIoStat st;
    if (!path_resolve(r, rel, full, sizeof(full)) || sceIoGetstat(full, &st) < 0) return -1;
    return (int64_t)st.st_size;
}

// ------------------------------------------------------------------------------------------------ files
struct File {
    SceUID fd = -1;
    FileMode mode = FileMode::Read;
    int64_t phys = 0;       // OS file position
    int64_t size = 0;       // known size (Read mode), grows with writes
    uint8_t* buf = nullptr;
    size_t cap = 0;
    size_t buf_off = 0;     // Read: next unread byte in buf        Write: unused
    size_t buf_len = 0;     // Read: valid bytes in buf             Write: pending bytes
    char path[256] = {0};   // Read mode: to open the file again when a read fails (stale handle after sleep)
};

static std::atomic<uint32_t> g_file_reopens{0};
// A read that fails (sceIoRead < 0) on a file that was fine: the descriptor may have gone stale while the console slept. Open it again,
// seek back to where it was and let the caller read once more. One try per failed read.
static bool file_reopen_for_read(File* f) {
    if (f->mode != FileMode::Read || !f->path[0]) return false;
    const SceUID fd = sceIoOpen(f->path, SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    if (sceIoLseek(fd, f->phys, SCE_SEEK_SET) < 0) { sceIoClose(fd); return false; }
    sceIoClose(f->fd);
    f->fd = fd;
    g_file_reopens++;
    logf("file: %s read failed, opened again at %lld", f->path, (long long)f->phys);
    return true;
}

File* file_open(Root r, const char* rel, FileMode m, size_t buffer_bytes) {
    char full[256];
    if (!path_resolve(r, rel, full, sizeof(full))) return nullptr;
    int flags = SCE_O_RDONLY;
    if (m == FileMode::WriteTruncate) {
        // Vita3K does not honour SCE_O_TRUNC (a shorter rewrite keeps the old tail): remove first, so the file is really new.
        sceIoRemove(full);
        flags = SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC;
    }
    if (m == FileMode::Append) flags = SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND;
    SceUID fd = sceIoOpen(full, flags, 0777);
    if (fd < 0) return nullptr;
    File* f = new File();
    f->fd = fd;
    f->mode = m;
    if (m == FileMode::Read) snprintf(f->path, sizeof(f->path), "%s", full);
    if (m == FileMode::Read) {
        SceOff end = sceIoLseek(fd, 0, SCE_SEEK_END);
        sceIoLseek(fd, 0, SCE_SEEK_SET);
        f->size = end < 0 ? 0 : (int64_t)end;
    } else if (m == FileMode::Append) {
        SceOff end = sceIoLseek(fd, 0, SCE_SEEK_CUR);
        f->phys = f->size = end < 0 ? 0 : (int64_t)end;
    }
    if (buffer_bytes) {
        f->buf = (uint8_t*)memalign(64, buffer_bytes);
        if (f->buf) f->cap = buffer_bytes;
    }
    return f;
}

int64_t file_size(File* f) { return f->mode == FileMode::Read ? f->size : f->phys + (int64_t)f->buf_len; }

int64_t file_tell(File* f) {
    if (f->mode == FileMode::Read) return f->phys - (int64_t)(f->buf_len - f->buf_off);
    return f->phys + (int64_t)f->buf_len;
}

bool file_flush(File* f) {
    if (f->mode == FileMode::Read || f->buf_len == 0) return true;
    SceSSize w = sceIoWrite(f->fd, f->buf, f->buf_len);
    bool ok = w == (SceSSize)f->buf_len;
    f->phys += f->buf_len;
    f->size = f->phys;
    f->buf_len = 0;
    return ok;
}

bool file_seek(File* f, int64_t offset) {
    if (f->mode != FileMode::Read) {
        if (!file_flush(f)) return false;
        SceOff p = sceIoLseek(f->fd, offset, SCE_SEEK_SET);
        if (p < 0) return false;
        f->phys = (int64_t)p;
        return true;
    }
    int64_t buf_start = f->phys - (int64_t)f->buf_len;
    if (f->buf_len && offset >= buf_start && offset <= f->phys) {  // inside the read-ahead window
        f->buf_off = (size_t)(offset - buf_start);
        return true;
    }
    SceOff p = sceIoLseek(f->fd, offset, SCE_SEEK_SET);
    if (p < 0 && file_reopen_for_read(f)) p = sceIoLseek(f->fd, offset, SCE_SEEK_SET);
    if (p < 0) return false;
    f->phys = (int64_t)p;
    f->buf_off = f->buf_len = 0;
    return true;
}

size_t file_read(File* f, void* dst, size_t n) {
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < n) {
        if (f->buf_off < f->buf_len) {
            size_t take = f->buf_len - f->buf_off;
            if (take > n - done) take = n - done;
            memcpy(out + done, f->buf + f->buf_off, take);
            f->buf_off += take;
            done += take;
            continue;
        }
        size_t want = n - done;
        if (!f->buf || want >= f->cap) {  // large request: straight into the destination
            SceSSize r = sceIoRead(f->fd, out + done, want);
            if (r < 0 && file_reopen_for_read(f)) r = sceIoRead(f->fd, out + done, want);
            if (r <= 0) break;
            f->phys += r;
            done += (size_t)r;
            if ((size_t)r < want) break;
        } else {
            SceSSize r = sceIoRead(f->fd, f->buf, f->cap);
            if (r < 0 && file_reopen_for_read(f)) r = sceIoRead(f->fd, f->buf, f->cap);
            if (r <= 0) break;
            f->phys += r;
            f->buf_off = 0;
            f->buf_len = (size_t)r;
        }
    }
    return done;
}

size_t file_write(File* f, const void* src, size_t n) {
    const uint8_t* in = (const uint8_t*)src;
    if (!f->buf) {
        SceSSize w = sceIoWrite(f->fd, in, n);
        if (w < 0) return 0;
        f->phys += w;
        f->size = f->phys;
        return (size_t)w;
    }
    size_t done = 0;
    while (done < n) {
        size_t space = f->cap - f->buf_len;
        size_t take = n - done < space ? n - done : space;
        memcpy(f->buf + f->buf_len, in + done, take);
        f->buf_len += take;
        done += take;
        if (f->buf_len == f->cap && !file_flush(f)) return done;
    }
    return done;
}

void file_close(File* f) {
    if (!f) return;
    file_flush(f);
    sceIoClose(f->fd);
    free(f->buf);
    delete f;
}

bool file_read_all(Root r, const char* rel, void** data, size_t* size) {
    File* f = file_open(r, rel, FileMode::Read);
    if (!f) return false;
    int64_t sz = f->size;
    void* p = malloc(sz ? (size_t)sz : 1);
    if (!p) { file_close(f); return false; }
    size_t got = file_read(f, p, (size_t)sz);
    file_close(f);
    if (got != (size_t)sz) { free(p); return false; }
    *data = p;
    *size = (size_t)sz;
    return true;
}

bool file_write_all(Root r, const char* rel, const void* data, size_t size) {
    File* f = file_open(r, rel, FileMode::WriteTruncate);
    if (!f) return false;
    size_t w = file_write(f, data, size);
    file_close(f);
    return w == size;
}

static int copy_tree_rec(const char* src_full, const char* dst_full, bool overwrite) {
    SceUID d = sceIoDopen(src_full);
    if (d < 0) return -1;
    mkdir_full(dst_full);
    int copied = 0;
    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(d, &ent) > 0) {
        if (!strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) { memset(&ent, 0, sizeof(ent)); continue; }
        char s[256], t[256];
        snprintf(s, sizeof(s), "%s/%s", src_full, ent.d_name);
        snprintf(t, sizeof(t), "%s/%s", dst_full, ent.d_name);
        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            int c = copy_tree_rec(s, t, overwrite);
            if (c > 0) copied += c;
        } else {
            SceIoStat st;
            if (!overwrite && sceIoGetstat(t, &st) >= 0) { memset(&ent, 0, sizeof(ent)); continue; }
            SceUID in = sceIoOpen(s, SCE_O_RDONLY, 0);
            if (in >= 0) sceIoRemove(t);   // see file_open: do not rely on SCE_O_TRUNC
            SceUID out = in >= 0 ? sceIoOpen(t, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777) : -1;
            if (in >= 0 && out >= 0) {
                static uint8_t chunk[64 * 1024];  // single-threaded installer, static to keep the stack small
                SceSSize n;
                bool ok = true;
                while ((n = sceIoRead(in, chunk, sizeof(chunk))) > 0) {
                    if (sceIoWrite(out, chunk, (SceSize)n) != n) { ok = false; break; }
                }
                if (ok) copied++;
            }
            if (in >= 0) sceIoClose(in);
            if (out >= 0) sceIoClose(out);
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(d);
    return copied;
}

int dir_copy_tree(const char* src_rel_app, const char* dst_rel_data, bool overwrite) {
    char s[256], t[256];
    if (!path_resolve(Root::App, src_rel_app, s, sizeof(s)) || !path_resolve(Root::Data, dst_rel_data, t, sizeof(t))) return -1;
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == '/') s[--n] = 0;
    n = strlen(t);
    while (n > 0 && t[n - 1] == '/') t[--n] = 0;
    return copy_tree_rec(s, t, overwrite);
}

// ------------------------------------------------------------------------------------------------ clocks
ClockReport clocks_read() {
    ClockReport c;
    c.arm = scePowerGetArmClockFrequency();
    c.bus = scePowerGetBusClockFrequency();
    c.gpu = scePowerGetGpuClockFrequency();
    c.xbar = scePowerGetGpuXbarClockFrequency();
    return c;
}

int clock_measure_mhz() {
    // subs+bne on the Cortex-A9 is one cycle an iteration (the taken branch is folded), so iterations per microsecond are MHz.
    // Another thread on this core can only make a run slower: the best of two.
    int best = 0;
    for (int run = 0; run < 2; ++run) {
        uint32_t n = 500000;
        const uint64_t t0 = now_us();
        // Align the 2x16-bit Thumb loop to an 8-byte fetch boundary so Cortex-A9 dual-issue fetches and folds it in 1 cycle/iter.
        asm volatile(".balign 8\n1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
        const uint64_t dt = now_us() - t0;
        if (dt == 0) continue;
        const int mhz = (int)((500000ull + dt / 2) / dt);
        if (mhz > best) best = mhz;
    }
    return best;
}

// Before asking for 444: measured where nothing on this core preempts it, and twice 100 ms apart when it reads low (a
// preempted loop reads low, and a PSVshellPlus profile may still be on its way), so a 500 MHz console is not put down.
static int clock_measure_for_decision() {
    const SceUID self = sceKernelGetThreadId();
    const int old_priority = sceKernelGetThreadCurrentPriority();
    sceKernelChangeThreadPriority(self, prio_abs(-32));
    int mhz = clock_measure_mhz();
    if (mhz < 470) {
        sceKernelDelayThread(100000);
        const int again = clock_measure_mhz();
        if (again > mhz) mhz = again;
    }
    sceKernelChangeThreadPriority(self, old_priority);
    return mhz;
}

static std::atomic<int> g_arm_requested{0};
static int g_bus_requested = 0;
static int g_gpu_requested = 0;
static int g_xbar_requested = 0;
static std::atomic<bool> g_arm_manual_set{false};
static std::atomic<bool> g_arm_defer_started{false};
static TbSpinLock g_arm_clock_lock;

// Defer boot ARM clock request by 1 s so PSVshellPlus can apply its 500 MHz title profile without racing us.
// Uses SCE_KERNEL_CPU_MASK_USER_2 directly so it never triggers core3_usable() before config_load().
static int deferred_arm_clock_thread(SceSize, void*) {
    while (!g_shutting_down.load(std::memory_order_acquire)) {
        const uint64_t elapsed = now_us();
        if (elapsed >= 1000000ull) break;
        const uint64_t rem = 1000000ull - elapsed;
        sceKernelDelayThread((SceUInt)(rem > 50000ull ? 50000ull : rem));
    }
    if (g_shutting_down.load(std::memory_order_acquire)) {
        sceKernelExitDeleteThread(0);
        return 0;
    }
    if (!g_arm_manual_set.load(std::memory_order_acquire)) {
        const int measured = clock_measure_for_decision();
        int req = 0, rc = 0, cur = 0;
        bool set_444 = false;
        {
            TbSpinGuard guard(g_arm_clock_lock);
            if (!g_arm_manual_set.load(std::memory_order_acquire)) {
                cur = scePowerGetArmClockFrequency();
                if (measured >= 470) {
                    // 500 MHz plugin profile active: leave it untouched now, but keep a 444 MHz floor
                    // so post-resume recovers any drop to 333 MHz without ever clobbering 500 MHz.
                    g_arm_requested.store(444, std::memory_order_release);
                    req = 500;
                } else if (cur > 444) {
                    g_arm_requested.store(cur, std::memory_order_release);
                    req = cur;
                } else {
                    req = 444;
                    rc = scePowerSetArmClockFrequency(444);
                    g_arm_requested.store(444, std::memory_order_release);
                    cur = scePowerGetArmClockFrequency();
                    set_444 = true;
                }
            }
        }
        if (req > 0 && !g_shutting_down.load(std::memory_order_acquire)) {
            const int final_mhz = set_444 ? clock_measure_mhz() : measured;
            logf("clocks: deferred 1s ARM check: %d->%d (rc=0x%08X), measures %d MHz%s",
                 req, cur, (unsigned)rc, final_mhz, measured >= 470 ? " (profile active)" : "");
        }
    }
    sceKernelExitDeleteThread(0);
    return 0;
}

ClockReport clocks_set_max() {
    ClockReport c;
    c.req_arm = 444; c.req_bus = 222; c.req_gpu = 222; c.req_xbar = 166;
    g_bus_requested = c.req_bus;
    g_gpu_requested = c.req_gpu;
    g_xbar_requested = c.req_xbar;
    c.rc_bus = scePowerSetBusClockFrequency(c.req_bus);
    c.rc_gpu = scePowerSetGpuClockFrequency(c.req_gpu);
    c.rc_xbar = scePowerSetGpuXbarClockFrequency(c.req_xbar);

    bool deferred = false;
    bool set_arm = false;
    int measured_arm = 0;
    if (!g_arm_manual_set.load(std::memory_order_acquire)) {
        if (now_us() < 1000000ull && !g_arm_defer_started.exchange(true, std::memory_order_acq_rel)) {
            const SceUID id = sceKernelCreateThread("plat-armclk", deferred_arm_clock_thread, prio_abs(0), 0x4000, 0,
                                                    SCE_KERNEL_CPU_MASK_USER_2, nullptr);
            if (id >= 0) {
                if (sceKernelStartThread(id, 0, nullptr) >= 0) deferred = true;
                else sceKernelDeleteThread(id);
            }
        }
        if (!deferred) {
            measured_arm = clock_measure_mhz();
            TbSpinGuard guard(g_arm_clock_lock);
            if (!g_arm_manual_set.load(std::memory_order_acquire)) {
                const int cur_arm = scePowerGetArmClockFrequency();
                if (measured_arm >= 470) {
                    c.req_arm = 500;
                    c.rc_arm = 0;
                    g_arm_requested.store(444, std::memory_order_release);
                } else if (cur_arm > 444) {
                    c.req_arm = cur_arm;
                    c.rc_arm = 0;
                    g_arm_requested.store(cur_arm, std::memory_order_release);
                } else {
                    c.rc_arm = scePowerSetArmClockFrequency(c.req_arm);
                    g_arm_requested.store(c.req_arm, std::memory_order_release);
                    set_arm = true;
                }
            }
        } else {
            c.req_arm = 0;
        }
    } else {
        c.req_arm = g_arm_requested.load(std::memory_order_acquire);
    }

    ClockReport r = clocks_read();
    c.arm = r.arm; c.bus = r.bus; c.gpu = r.gpu; c.xbar = r.xbar;
    if (deferred) {
        logf("clocks: bus %d->%d (rc=0x%08X) gpu %d->%d (rc=0x%08X) xbar %d->%d (rc=0x%08X); ARM request deferred 1s (reported %d MHz)",
             c.req_bus, c.bus, (unsigned)c.rc_bus, c.req_gpu, c.gpu, (unsigned)c.rc_gpu,
             c.req_xbar, c.xbar, (unsigned)c.rc_xbar, c.arm);
    } else {
        const int final_mhz = set_arm ? clock_measure_mhz() : (measured_arm > 0 ? measured_arm : clock_measure_mhz());
        logf("clocks: arm %d->%d (rc=0x%08X) bus %d->%d (rc=0x%08X) gpu %d->%d (rc=0x%08X) xbar %d->%d (rc=0x%08X)",
             c.req_arm, c.arm, (unsigned)c.rc_arm, c.req_bus, c.bus, (unsigned)c.rc_bus, c.req_gpu, c.gpu, (unsigned)c.rc_gpu,
             c.req_xbar, c.xbar, (unsigned)c.rc_xbar);
        logf("clocks: the ARM core measures %d MHz (the system reports %d)", final_mhz, c.arm);
    }
    return c;
}

// ------------------------------------------------------------------------------------------------ memory
bool mem_info(MemInfo* out) {
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    int rc = sceKernelGetFreeMemorySize(&info);
    if (rc >= 0) {
        out->user_free = info.size_user;
        out->cdram_free = info.size_cdram;
        out->phycont_free = info.size_phycont;
    }
    struct mallinfo mi = mallinfo();
    out->malloc_arena = mi.arena;
    out->malloc_used = mi.uordblks;
    out->malloc_free = mi.fordblks;
    return rc >= 0;
}

bool mem_alloc_block(const char* name, size_t size, size_t align, MemBlock* out) {
    *out = MemBlock();
    const size_t kPage = 4096, kMiB = 1024 * 1024;
    size_t rounded = size >= kMiB ? ((size + kMiB - 1) / kMiB) * kMiB : ((size + kPage - 1) / kPage) * kPage;
    if (align < kPage) align = kPage;

    // First try: ask the kernel for the alignment directly (UNVERIFIED that USER_RW honours > 4 KiB alignments on hardware;
    // Vita3K honours SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT).
    SceKernelAllocMemBlockOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    opt.alignment = (SceSize)align;
    SceUID uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SceSize)rounded, align > kPage ? &opt : nullptr);
    void* base = nullptr;
    if (uid >= 0) sceKernelGetMemBlockBase(uid, &base);
    if (uid >= 0 && base && (((uintptr_t)base) & (align - 1)) == 0) {
        out->base = out->raw_base = base;
        out->size = out->raw_size = rounded;
        out->uid = uid;
        logf("mem_alloc_block '%s': %u KiB at %p (uid 0x%X, kernel-aligned %u KiB)", name, (unsigned)(rounded / 1024), base, (unsigned)uid,
             (unsigned)(align / 1024));
        return true;
    }
    // Fallback: over-allocate and align by hand.
    if (uid >= 0) sceKernelFreeMemBlock(uid);
    size_t big = rounded + align;
    big = ((big + kMiB - 1) / kMiB) * kMiB;
    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SceSize)big, nullptr);
    if (uid < 0) {
        logf("mem_alloc_block '%s': %u KiB FAILED rc=0x%08X", name, (unsigned)(big / 1024), (unsigned)uid);
        return false;
    }
    base = nullptr;
    sceKernelGetMemBlockBase(uid, &base);
    uintptr_t a = ((uintptr_t)base + align - 1) & ~(uintptr_t)(align - 1);
    out->raw_base = base;
    out->raw_size = big;
    out->base = (void*)a;
    out->size = rounded;
    out->uid = uid;
    logf("mem_alloc_block '%s': %u KiB raw %p aligned %p (manual %u KiB alignment, uid 0x%X)", name, (unsigned)(big / 1024), base,
         out->base, (unsigned)(align / 1024), (unsigned)uid);
    return true;
}

void mem_free_block(MemBlock* b) {
    if (b && b->uid >= 0) sceKernelFreeMemBlock(b->uid);
    if (b) *b = MemBlock();
}

uint64_t mem_touch_pages(void* base, size_t size) {
    uint64_t t0 = now_us();
    volatile uint8_t* p = (volatile uint8_t*)base;
    for (size_t i = 0; i < size; i += 4096) p[i] = p[i];  // read-modify-write keeps content, faults the page in
    return now_us() - t0;
}

// ------------------------------------------------------------------------------------------------ threads
struct Thread {
    SceUID thid = -1;
    ThreadFn fn = nullptr;
    void* arg = nullptr;
};

extern "C" void infected_vfp_enable_ftz(void) __attribute__((weak));

static int thread_tramp(SceSize args, void* argp) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
    if (infected_vfp_enable_ftz != nullptr) infected_vfp_enable_ftz();
#pragma GCC diagnostic pop
    Thread* t = args >= sizeof(Thread*) ? *(Thread**)argp : nullptr;
    if (t && t->fn) t->fn(t->arg);
    return 0;
}

// ---- the thread table of the freeze watchdog: every thread thread_start makes, the main thread and the power thread.
namespace {
struct RegThread {
    std::atomic<int> ready{0};   // 0 = free, 1 = writing/removing, 2 = live
    SceUID id = -1;
    char name[24]{};
    int core = -1;
    int prio = 0;
};
constexpr int kMaxRegThreads = 40;
RegThread g_reg[kMaxRegThreads];
void reg_add(SceUID id, const char* name, int core, int prio) {
    for (int i = 0; i < kMaxRegThreads; i++) {
        int expected = 0;
        if (!g_reg[i].ready.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_relaxed)) continue;
        RegThread& r = g_reg[i];
        r.id = id;
        snprintf(r.name, sizeof(r.name), "%s", name ? name : "?");
        r.core = core;
        r.prio = prio;
        r.ready.store(2, std::memory_order_release);
        return;
    }
}
void reg_remove(SceUID id) {
    for (int i = 0; i < kMaxRegThreads; i++) {
        if (g_reg[i].ready.load(std::memory_order_acquire) != 2 || g_reg[i].id != id) continue;
        int expected = 2;
        if (g_reg[i].ready.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            g_reg[i].id = -1;
            g_reg[i].ready.store(0, std::memory_order_release);
            return;
        }
    }
}
}  // namespace

void thread_register_self(const char* name) { reg_add(sceKernelGetThreadId(), name, -1, 0); }

int thread_snapshot(ThreadSnap* out, int max) {
    int n = 0;
    for (int i = 0; i < kMaxRegThreads && n < max; i++) {
        const RegThread& r = g_reg[i];
        if (r.ready.load(std::memory_order_acquire) != 2) continue;
        ThreadSnap& s = out[n++];
        snprintf(s.name, sizeof(s.name), "%s", r.name);
        s.id = (int)r.id;
        s.core = r.core;
        s.prio = r.prio;
        SceKernelThreadInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelGetThreadInfo(r.id, &info) == 0) {
            s.status = (int)info.status;
            s.wait_type = (unsigned)info.waitType;
            s.wait_id = (int)info.waitId;
            s.cpu = (int)info.currentCpuId;
            s.run_us = (uint64_t)info.runClocks;
        } else {
            s.status = -1;
        }
    }
    return n;
}

bool file_write_sync(const char* path, const char* data, size_t len, bool append) {
    if (!append) sceIoRemove(path);   // Vita3K ignores SCE_O_TRUNC: remove first to avoid trailing bytes
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | (append ? SCE_O_APPEND : SCE_O_TRUNC), 0777);
    if (fd < 0) return false;
    const SceSSize w = len ? sceIoWrite(fd, data, (SceSize)len) : 0;
    sceIoSyncByFd(fd, 0);
    sceIoClose(fd);
    return w == (SceSSize)len;
}

Thread* thread_start(const ThreadDesc& d) {
    Thread* t = new Thread();
    t->fn = d.fn;
    t->arg = d.arg;
    size_t stack = d.stack_bytes < 0x4000 ? 0x4000 : ((d.stack_bytes + 0xFFF) & ~(size_t)0xFFF);
    t->thid = sceKernelCreateThread(d.name, thread_tramp, prio_abs(d.priority), (SceSize)stack, 0, core_mask(d.core), nullptr);
    if (t->thid < 0) {
        logf("thread_start '%s': sceKernelCreateThread failed 0x%08X (stack %u KiB)", d.name, (unsigned)t->thid, (unsigned)(stack / 1024));
        delete t;
        return nullptr;
    }
    int rc = sceKernelStartThread(t->thid, sizeof(Thread*), &t);
    if (rc < 0) {
        logf("thread_start '%s': sceKernelStartThread failed 0x%08X", d.name, (unsigned)rc);
        sceKernelDeleteThread(t->thid);
        delete t;
        return nullptr;
    }
    reg_add(t->thid, d.name, d.core, d.priority);
    if (d.core == 3 && core3_usable()) {
        helpers_lock();
        for (int i = 0; i < kMaxHelpers; i++)
            if (!g_helpers[i]) { g_helpers[i] = t; break; }
        helpers_unlock();
    }
    return t;
}

bool thread_join(Thread* t) {
    if (!t) return true;
    helpers_lock();
    for (int i = 0; i < kMaxHelpers; i++)
        if (g_helpers[i] == t) g_helpers[i] = nullptr;
    helpers_unlock();
    int stat = 0;
    SceUInt timeout = 2000000u;
    const int rc = sceKernelWaitThreadEnd(t->thid, &stat, &timeout);
    if (rc < 0) {
        logf("thread_join: thid=0x%08X timed out / failed (0x%08X) after 2s; leaving thread running",
             (unsigned)t->thid, (unsigned)rc);
        return false;
    }
    sceKernelDeleteThread(t->thid);
    reg_remove(t->thid);
    delete t;
    return true;
}

int thread_current_id() { return (int)sceKernelGetThreadId(); }
int thread_current_core() { return (int)sceKernelGetCpuId(); }

bool thread_set_core(Thread* t, int core) {
    SceUID id = t ? t->thid : sceKernelGetThreadId();
    return sceKernelChangeThreadCpuAffinityMask(id, core_mask(core)) >= 0;
}

bool core3_reprobe() {
    if (!g_core3_allowed) return false;
    const bool was = g_core3_state == 1;
    if (g_core3_state < 0) return core3_usable();
    const bool now = core3_probe();
    if (was && !now) {
        g_core3_state = 0;   // core_mask(3) now answers core 2
        int moved = 0;
        helpers_lock();
        for (int i = 0; i < kMaxHelpers; i++)
            if (g_helpers[i] && thread_set_core(g_helpers[i], 3)) moved++;
        helpers_unlock();
        g_c3_moved += (uint32_t)moved;
        logf("core3: after the resume the fourth core is gone: %d helper thread(s) moved to core 2", moved);
    } else if (!was && now) {
        g_core3_state = 1;
        logf("core3: after the resume the fourth core is usable (threads already running stay where they are)");
    } else {
        logf("core3: after the resume the fourth core is %s, helper threads stay valid", now ? "still usable" : "still unavailable");
    }
    return g_core3_state == 1;
}

bool thread_set_priority(Thread* t, int priority) {
    SceUID id = t ? t->thid : sceKernelGetThreadId();   // the SDK doc example passes sceKernelGetThreadId() for the calling thread
    return sceKernelChangeThreadPriority(id, prio_abs(priority)) >= 0;
}

struct Mutex {
    SceKernelLwMutexWork work;
};
Mutex* mutex_create(const char* name) {
    Mutex* m = (Mutex*)memalign(8, sizeof(Mutex));
    if (!m) return nullptr;
    memset(m, 0, sizeof(*m));
    const char* n = name ? name : "plat-mutex";
    if (sceKernelCreateLwMutex(&m->work, n, SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr) < 0 &&
        sceKernelCreateLwMutex(&m->work, n, 0, 0, nullptr) < 0) {
        free(m);
        return nullptr;
    }
    return m;
}
void mutex_lock(Mutex* m) { sceKernelLockLwMutex(&m->work, 1, nullptr); }
void mutex_unlock(Mutex* m) { sceKernelUnlockLwMutex(&m->work, 1); }
void mutex_destroy(Mutex* m) {
    if (!m) return;
    sceKernelDeleteLwMutex(&m->work);
    free(m);
}

struct Event {
    SceUID evid = -1;
    std::atomic<uint32_t> state{0};
    std::atomic<uint32_t> waiters{0};
    bool auto_reset = true;
};
Event* event_create(bool auto_reset, bool initially_signalled) {
    Event* e = new Event();
    e->auto_reset = auto_reset;
    e->state.store(initially_signalled ? 1u : 0u, std::memory_order_relaxed);
    e->evid = sceKernelCreateEventFlag("plat-event", SCE_EVENT_WAITMULTIPLE, 0, nullptr);
    if (e->evid < 0) { delete e; return nullptr; }
    return e;
}
void event_signal(Event* e) {
    e->state.store(1u, std::memory_order_seq_cst);
    if (e->waiters.load(std::memory_order_seq_cst) != 0u) {
        sceKernelSetEventFlag(e->evid, 1);
    }
}
void event_reset(Event* e) {
    e->state.store(0u, std::memory_order_seq_cst);
    sceKernelClearEventFlag(e->evid, ~1u);  // the argument is the pattern that is ANDed (PSP/Vita semantics)
}
static bool event_try_consume(Event* e) {
    if (e->auto_reset) {
        uint32_t expected = 1u;
        return e->state.compare_exchange_strong(expected, 0u, std::memory_order_acq_rel, std::memory_order_acquire);
    }
    return e->state.load(std::memory_order_acquire) != 0u;
}
bool event_wait(Event* e, int64_t timeout_us) {
    if (event_try_consume(e)) return true;
    if (timeout_us == 0) return false;
    for (int i = 0; i < 64; ++i) {
        asm volatile("yield" ::: "memory");
        if (event_try_consume(e)) return true;
    }
    const unsigned int mode = SCE_EVENT_WAITOR | (e->auto_reset ? SCE_EVENT_WAITCLEAR : 0u);
    const uint64_t deadline_us = (timeout_us > 0) ? (now_us() + static_cast<uint64_t>(timeout_us)) : 0ull;
    for (;;) {
        e->waiters.fetch_add(1u, std::memory_order_seq_cst);
        if (event_try_consume(e)) {
            e->waiters.fetch_sub(1u, std::memory_order_acq_rel);
            return true;
        }
        unsigned int out = 0;
        int rc;
        if (timeout_us < 0) {
            rc = sceKernelWaitEventFlag(e->evid, 1, mode, &out, nullptr);
        } else {
            const uint64_t now = now_us();
            if (now >= deadline_us) {
                e->waiters.fetch_sub(1u, std::memory_order_acq_rel);
                return event_try_consume(e);
            }
            const uint64_t rem = deadline_us - now;
            SceUInt to = rem > 0x7FFFFFFFull ? 0x7FFFFFFFu : static_cast<SceUInt>(rem);
            rc = sceKernelWaitEventFlag(e->evid, 1, mode, &out, &to);
        }
        e->waiters.fetch_sub(1u, std::memory_order_acq_rel);
        if (event_try_consume(e)) return true;
        if (rc < 0) return false;
    }
}
void event_destroy(Event* e) {
    if (!e) return;
    sceKernelDeleteEventFlag(e->evid);
    delete e;
}

// ------------------------------------------------------------------------------------------------ pad
namespace {
constexpr uint64_t kHwPollCacheUs = 2000ull;      // 2 ms cache for sceCtrlPeekBufferPositive2 & sceTouchPeek
constexpr uint64_t kPortInfoCacheUs = 500000ull;  // 500 ms TTL for sceCtrlGetControllerPortInfo

constexpr uint32_t kGamepadButtonMask = 0x0000FFFFu;  // SELECT, L3, R3, START, D-pad, L/R/L1/R1/L2/R2, face buttons

TbSpinLock g_pad_lock;
SceCtrlPortInfo g_port_info{};
uint64_t g_port_info_us = 0;
bool g_port_info_ok = false;
int g_last_active_port = -1;
bool g_virt_ext_triggers = false;
int g_logged_active_port = -2;
uint8_t g_logged_port_type = 0xFFu;
int g_logged_ext_triggers = -1;

bool ctrl_has_input(const SceCtrlData& d) {
    if ((d.buttons & kGamepadButtonMask) != 0u) return true;
    if (d.lt >= 32 || d.rt >= 32) return true;
    // Ignore all-zero uninitialized/digital-only samples where sticks read 0 instead of center 128.
    if (d.lx == 0 && d.ly == 0 && d.rx == 0 && d.ry == 0) return false;
    auto stick_moved = [](uint8_t v) { return v > 148 || v < 108; };  // |v - 128| > 20
    return stick_moved(d.lx) || stick_moved(d.ly) || stick_moved(d.rx) || stick_moved(d.ry);
}

struct HwPadCache {
    uint64_t stamp_us = 0;
    PadState state{};
    bool valid = false;
} g_pad_cache;
std::atomic<bool> g_pad_fresh{false};

TbSpinLock g_touch_lock;
bool g_touch_started = false;
bool g_touch_down_before = false;
uint64_t g_touch_stamp_us = 0;
SceTouchData g_touch_data{};
int g_touch_rc = 0;
bool g_touch_valid = false;

bool g_back_touch_started = false;
uint64_t g_back_touch_stamp_us = 0;
SceTouchData g_back_touch_data{};
int g_back_touch_rc = 0;
bool g_back_touch_valid = false;

void poll_rear_touch(uint64_t now, bool fresh, bool* rear_left, bool* rear_right) {
    *rear_left = false;
    *rear_right = false;
    TbSpinGuard guard(g_touch_lock);
    if (!g_back_touch_started) {
        g_back_touch_started = true;
        sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    }
    if (fresh || !g_back_touch_valid || (now - g_back_touch_stamp_us) >= kHwPollCacheUs) {
        memset(&g_back_touch_data, 0, sizeof(g_back_touch_data));
        g_back_touch_rc = sceTouchPeek(SCE_TOUCH_PORT_BACK, &g_back_touch_data, 1);
        g_back_touch_stamp_us = now;
        g_back_touch_valid = (g_back_touch_rc >= 0);
    }
    if (g_back_touch_rc < 1) return;
    // Standard 1920 x 1088 back touch coordinates: upper-inner finger zones avoid accidental palm/grip misfires.
    for (unsigned i = 0; i < g_back_touch_data.reportNum && i < SCE_TOUCH_MAX_REPORT; ++i) {
        const int x = g_back_touch_data.report[i].x;
        const int y = g_back_touch_data.report[i].y;
        if (y >= 80 && y <= 520) {
            if (x >= 180 && x <= 860) *rear_left = true;
            if (x >= 1060 && x <= 1740) *rear_right = true;
        }
    }
}

void refresh_port_info_locked(uint64_t now) {
    if (g_port_info_ok && (now - g_port_info_us) < kPortInfoCacheUs) return;
    SceCtrlPortInfo info{};
    if (sceCtrlGetControllerPortInfo(&info) >= 0) {
        g_port_info = info;
        g_port_info_ok = true;
    } else {
        g_port_info_ok = false;
    }
    g_port_info_us = now;
}
}  // namespace

void pad_set_fresh(bool on) { g_pad_fresh.store(on, std::memory_order_release); }

bool pad_poll(PadState* out) {
    *out = PadState();
    TbSpinGuard guard(g_pad_lock);
    const uint64_t now = now_us();
    const bool fresh = g_pad_fresh.load(std::memory_order_acquire);
    if (!fresh &&
        g_pad_cache.valid && (now - g_pad_cache.stamp_us) < kHwPollCacheUs) {
        *out = g_pad_cache.state;
        out->time_us = now;
        return true;
    }

    refresh_port_info_locked(now);

    SceCtrlData d;
    memset(&d, 0, sizeof(d));
    bool got = false;
    int active_port = -1;

    const bool is_pstv = (sceKernelIsPSVitaTV() != 0);

    if (g_port_info_ok) {
        // Build a deduplicated list of real controller ports (handheld PHY + paired wireless controllers).
        // Never poll SCE_CTRL_TYPE_VIRT on ports 1..4 ahead of handheld port 0 (PHY): VitaOS and virtual-pad
        // plugins expose virtual mirrors on port 1/0 that must not steal input or force 4-trigger DS3/DS4 mode.
        int real_ports[5] = {0, 0, 0, 0, 0};
        int real_count = 0;
        auto push_real = [&](int port) {
            for (int i = 0; i < real_count; ++i)
                if (real_ports[i] == port) return;
            if (real_count < 5) real_ports[real_count++] = port;
        };
        if (!is_pstv) {
            if (g_port_info.port[0] == SCE_CTRL_TYPE_PHY) push_real(0);
            if (g_port_info.port[0] == SCE_CTRL_TYPE_VIRT) {
                // MiniVitaTV on handheld Vita: built-in controls move to PHY on ports 1..4.
                for (int p = 1; p <= 4; ++p)
                    if (g_port_info.port[p] == SCE_CTRL_TYPE_PHY) push_real(p);
            }
        }
        for (int p = 1; p <= 4; ++p)
            if (g_port_info.port[p] == SCE_CTRL_TYPE_DS3 || g_port_info.port[p] == SCE_CTRL_TYPE_DS4) push_real(p);
        if (g_port_info.port[0] == SCE_CTRL_TYPE_DS3 || g_port_info.port[0] == SCE_CTRL_TYPE_DS4) push_real(0);
        for (int p = 1; p <= 4; ++p)
            if (g_port_info.port[p] == SCE_CTRL_TYPE_PHY) push_real(p);
        for (int p = 1; p <= 4; ++p)
            if (g_port_info.port[p] != SCE_CTRL_TYPE_UNPAIRED && g_port_info.port[p] != SCE_CTRL_TYPE_VIRT) push_real(p);

        SceCtrlData polled[5]{};
        bool valid[5]{};
        for (int i = 0; i < real_count; ++i) {
            const int p = real_ports[i];
            if (sceCtrlPeekBufferPositive2(p, &polled[p], 1) > 0) {
                valid[p] = true;
            }
        }
        // Keep the current active real port if it is receiving input; otherwise switch to any real port with input.
        if (g_last_active_port >= 0 && g_last_active_port <= 4 && valid[g_last_active_port] &&
            ctrl_has_input(polled[g_last_active_port])) {
            d = polled[g_last_active_port];
            active_port = g_last_active_port;
            got = true;
        }
        if (!got) {
            for (int i = 0; i < real_count; ++i) {
                const int p = real_ports[i];
                if (valid[p] && ctrl_has_input(polled[p])) {
                    d = polled[p];
                    active_port = p;
                    g_last_active_port = p;
                    got = true;
                    break;
                }
            }
        }
        // While idle, stick to g_last_active_port if still a valid real port, otherwise pick the highest-priority real port.
        if (!got && g_last_active_port >= 0 && g_last_active_port <= 4 && valid[g_last_active_port]) {
            d = polled[g_last_active_port];
            active_port = g_last_active_port;
            got = true;
        }
        if (!got) {
            for (int i = 0; i < real_count; ++i) {
                const int p = real_ports[i];
                if (valid[p]) {
                    d = polled[p];
                    active_port = p;
                    g_last_active_port = p;
                    got = true;
                    break;
                }
            }
        }
        // Fallback ONLY when no real PHY/DS3/DS4 port responded (e.g. reVita spoofing port 0 as VIRT or PSTV virtual port).
        if (!got) {
            int cands[5] = {0, 0, 0, 0, 0};
            int cand_count = 0;
            auto push_cand = [&](int port) {
                for (int i = 0; i < cand_count; ++i)
                    if (cands[i] == port) return;
                if (cand_count < 5) cands[cand_count++] = port;
            };
            if (g_port_info.port[0] == SCE_CTRL_TYPE_VIRT) push_cand(0);
            if (is_pstv) {
                for (int p = 1; p <= 4; ++p)
                    if (g_port_info.port[p] == SCE_CTRL_TYPE_VIRT) push_cand(p);
            }
            push_cand(0);
            for (int i = 0; i < cand_count; ++i) {
                if (sceCtrlPeekBufferPositive2(cands[i], &d, 1) > 0) {
                    active_port = cands[i];
                    g_last_active_port = active_port;
                    got = true;
                    break;
                }
            }
        }
    } else {
        if (sceCtrlPeekBufferPositive2(0, &d, 1) > 0) {
            active_port = 0;
            got = true;
        }
    }
    if (!got) {
        g_port_info_ok = false;  // refresh port table next poll in case a controller connected/disconnected
        memset(&d, 0, sizeof(d));
        if (sceCtrlPeekBufferPositive(0, &d, 1) > 0) {
            active_port = 0;
            got = true;
        }
    }

    const uint64_t poll_us = now_us();
    out->time_us = poll_us;
    if (!got) {
        g_pad_cache.valid = false;
        return false;
    }

    uint8_t port_type = SCE_CTRL_TYPE_PHY;
    if (g_port_info_ok && active_port >= 0 && active_port <= 4) {
        port_type = g_port_info.port[active_port];
    }
    if (port_type == SCE_CTRL_TYPE_VIRT) {
        if (d.lt >= 64 || d.rt >= 64) g_virt_ext_triggers = true;
    } else {
        g_virt_ext_triggers = false;
    }
    // Never blindly treat SCE_CTRL_TYPE_VIRT on a handheld Vita as a 4-trigger DS3/DS4:
    // sceCtrlPeekBufferPositive2 maps handheld L/R to SCE_CTRL_L1/R1, so ext_triggers is only true
    // for real DS3/DS4, PSTV virtual pads, or a VIRT pad that actually reports analog lt/rt >= 64.
    const bool ext_triggers = (port_type == SCE_CTRL_TYPE_DS3 || port_type == SCE_CTRL_TYPE_DS4 ||
                               (port_type == SCE_CTRL_TYPE_VIRT && (is_pstv || g_virt_ext_triggers)));
    if (active_port != g_logged_active_port || port_type != g_logged_port_type ||
        (ext_triggers ? 1 : 0) != g_logged_ext_triggers) {
        g_logged_active_port = active_port;
        g_logged_port_type = port_type;
        g_logged_ext_triggers = ext_triggers ? 1 : 0;
        logf("pad: is_pstv=%d ports=[%u,%u,%u,%u,%u] active=%d type=%u ext_triggers=%d",
             is_pstv ? 1 : 0,
             g_port_info_ok ? (unsigned)g_port_info.port[0] : 255u,
             g_port_info_ok ? (unsigned)g_port_info.port[1] : 255u,
             g_port_info_ok ? (unsigned)g_port_info.port[2] : 255u,
             g_port_info_ok ? (unsigned)g_port_info.port[3] : 255u,
             g_port_info_ok ? (unsigned)g_port_info.port[4] : 255u,
             active_port, (unsigned)port_type, ext_triggers ? 1 : 0);
    }
    out->has_ext_triggers = ext_triggers;
    out->lt = d.lt;
    out->rt = d.rt;
    out->raw_buttons = d.buttons;

    uint32_t b = d.buttons & (PAD_SELECT | PAD_START | PAD_UP | PAD_RIGHT | PAD_DOWN | PAD_LEFT |
                              PAD_TRIANGLE | PAD_CIRCLE | PAD_CROSS | PAD_SQUARE);
    if (ext_triggers) {
        // On DS3/DS4 (or external VIRT on ports 1..4) via sceCtrlPeekBufferPositive2, L1/R1 are bumpers and L2/R2
        // (which share 0x100/0x200 with handheld LTRIGGER/RTRIGGER) are triggers. Keep L1/R1 and L2/R2 distinct.
        if (d.buttons & SCE_CTRL_L1) b |= PAD_LTRIGGER;
        if (d.buttons & SCE_CTRL_R1) b |= PAD_RTRIGGER;
        if ((d.buttons & SCE_CTRL_L2) || d.lt >= 64) b |= PAD_L2;
        if ((d.buttons & SCE_CTRL_R2) || d.rt >= 64) b |= PAD_R2;
    } else {
        if (d.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_L1)) b |= PAD_LTRIGGER;
        if (d.buttons & (SCE_CTRL_RTRIGGER | SCE_CTRL_R1)) b |= PAD_RTRIGGER;
        poll_rear_touch(poll_us, fresh, &out->rear_left, &out->rear_right);
    }
    if (d.buttons & SCE_CTRL_L3) b |= PAD_L3;
    if (d.buttons & SCE_CTRL_R3) b |= PAD_R3;
    if (d.buttons & SCE_CTRL_PSBUTTON) b |= PAD_HOME;
    out->buttons = b;

    // Pass raw stick coordinates (0..255); pad_layout applies the player's configurable radial deadzone.
    out->lx = d.lx;
    out->ly = d.ly;
    out->rx = d.rx;
    out->ry = d.ry;
    g_pad_cache.state = *out;
    g_pad_cache.stamp_us = poll_us;
    g_pad_cache.valid = true;
    return true;
}

// Touch screen: the top-right corner is a button (the settings menu). The panel reports 1920 x 1088.
bool touch_corner_tap() {
    TbSpinGuard guard(g_touch_lock);
    if (!g_touch_started) {
        g_touch_started = true;
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    }
    const uint64_t now = now_us();
    if (!g_touch_valid || (now - g_touch_stamp_us) >= kHwPollCacheUs) {
        memset(&g_touch_data, 0, sizeof(g_touch_data));
        g_touch_rc = sceTouchPeek(SCE_TOUCH_PORT_FRONT, &g_touch_data, 1);
        g_touch_stamp_us = now;
        g_touch_valid = (g_touch_rc >= 0);
    }
    if (g_touch_rc < 1) {
        g_touch_down_before = false;
        return false;
    }
    bool in_corner = false;
    for (unsigned i = 0; i < g_touch_data.reportNum && i < SCE_TOUCH_MAX_REPORT; ++i)
        if (g_touch_data.report[i].x >= 1920 - 310 && g_touch_data.report[i].y < 220) in_corner = true;
    const bool tap = in_corner && !g_touch_down_before;
    g_touch_down_before = in_corner;
    return tap;
}

bool enter_is_circle() {
    static std::atomic<int> s_cached{-1};
    int cached = s_cached.load(std::memory_order_acquire);
    if (cached >= 0) return cached != 0;

    static TbSpinLock s_lock;
    TbSpinGuard guard(s_lock);
    cached = s_cached.load(std::memory_order_relaxed);
    if (cached >= 0) return cached != 0;

    int val = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    int rc = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &val);
    if (rc == (int)SCE_APPUTIL_ERROR_NOT_INITIALIZED) {
        SceAppUtilInitParam init_param;
        SceAppUtilBootParam boot_param;
        memset(&init_param, 0, sizeof(init_param));
        memset(&boot_param, 0, sizeof(boot_param));
        (void)sceAppUtilInit(&init_param, &boot_param);
        rc = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &val);
    }
    const bool is_circle = (rc >= 0 && val == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE);
    s_cached.store(is_circle ? 1 : 0, std::memory_order_release);
    return is_circle;
}

// ---- 500 MHz through PSVshellPlus: a profile for this title that the game keeps in place (vita/psvshell/INFC00001 is the 500 variant).
// PSVSv0300 layout: "PSVS0300", lock flags 0x0b, then CPU, GPU, GPU-crossbar and bus clocks as little-endian words.
static const unsigned char kProfile500[28] = {'P', 'S', 'V', 'S', '0', '3', '0', '0', 0x0b, 0, 0, 0, 0xf4, 0x01, 0, 0, 0xde, 0, 0, 0, 0xde, 0, 0, 0, 0xa6, 0, 0, 0};
static const char kProfileDir[] = "ur0:data/PSVshell/profiles";
static const char kProfilePath[] = "ur0:data/PSVshell/profiles/INFC00001";
static const char kProfileTmp[] = "ur0:data/PSVshell/profiles/INFC00001.tmp";

bool psvshell_installed() {
    SceIoStat st;
    for (const char* dir : {"ur0:tai/", "ux0:tai/", "uma0:tai/", "imc0:tai/"}) {
        char path[64];
        snprintf(path, sizeof(path), "%sPSVshellPlus_Kernel.skprx", dir);
        if (sceIoGetstat(path, &st) >= 0) return true;
    }
    return clock_measure_mhz() >= 470;   // loaded from somewhere else: the plugin is plainly at work
}

static bool io_rename(const char* a, const char* b) { return sceIoRename(a, b) >= 0; }
static bool io_remove(const char* p) { return sceIoRemove(p) >= 0; }
static bool io_exists(const char* p) { SceIoStat st; return sceIoGetstat(p, &st) >= 0; }
static const filereplace::Ops& sceio_ops() {
    static const filereplace::Ops ops{&io_rename, &io_remove, &io_exists};
    return ops;
}

int psvshell_profile_set(int mhz) {
    // A run killed between the two renames left INFC00001.bak and no profile: the old one comes back first.
    if (filereplace::recover(sceio_ops(), kProfilePath)) logf("clock: the PSVshellPlus profile was restored from its .bak");
    unsigned char want[28], v444[28];
    memcpy(want, kProfile500, sizeof(want));
    memcpy(v444, kProfile500, sizeof(v444));
    v444[12] = 0xbc; v444[13] = 0x01;                 // 444 = 0x1bc
    if (mhz <= 444) memcpy(want, v444, sizeof(want));
    unsigned char have[40];
    int have_len = -1;
    const SceUID in = sceIoOpen(kProfilePath, SCE_O_RDONLY, 0);
    if (in >= 0) {
        have_len = sceIoRead(in, have, sizeof(have));
        sceIoClose(in);
    }
    if (in >= 0) {
        if (have_len == 28 && memcmp(have, want, 28) == 0) return 0;
        if (have_len != 28 || (memcmp(have, kProfile500, 28) != 0 && memcmp(have, v444, 28) != 0)) {
            logf("clock: %s is a profile of your own (not one of the game's two): left as it is", kProfilePath);
            return -1;
        }
    } else if (mhz <= 444) {
        return 0;                                       // 444 never creates a profile
    }
    SceIoStat st;
    if (sceIoGetstat("ur0:data/PSVshell", &st) < 0) sceIoMkdir("ur0:data/PSVshell", 0777);
    if (sceIoGetstat(kProfileDir, &st) < 0) sceIoMkdir(kProfileDir, 0777);
    const SceUID out = sceIoOpen(kProfileTmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (out < 0) {
        logf("clock: cannot write %s (0x%08X)", kProfileTmp, (unsigned)out);
        return -2;
    }
    const int wrote = sceIoWrite(out, want, sizeof(want));
    sceIoClose(out);
    if (wrote != (int)sizeof(want)) {
        logf("clock: short write to %s (%d)", kProfileTmp, wrote);
        sceIoRemove(kProfileTmp);
        return -2;
    }
    // sceIoRename may refuse an existing target: filereplace moves the old profile to .bak first (and never leaves a moment with none)
    if (filereplace::replace(sceio_ops(), kProfileTmp, kProfilePath) == filereplace::Result::Failed) {
        logf("clock: cannot rename the profile into place");
        sceIoRemove(kProfileTmp);
        return -2;
    }
    logf("clock: PSVshellPlus profile %s written (%d MHz)", kProfilePath, mhz <= 444 ? 444 : 500);
    return 1;
}

int clock_set_arm(int mhz, int* applied_mhz) {
    TbSpinGuard guard(g_arm_clock_lock);
    g_arm_manual_set.store(true, std::memory_order_release);
    g_arm_requested.store(mhz, std::memory_order_release);
    const int rc = scePowerSetArmClockFrequency(mhz);
    const int now = scePowerGetArmClockFrequency();
    if (applied_mhz) *applied_mhz = now;
    logf("clock: ARM %d MHz requested, rc=0x%08X, reads back %d MHz", mhz, (unsigned)rc, now);
    return rc;
}

// ------------------------------------------------------------------------------------------------ power
static std::atomic<bool> g_power_tick_on{true};
static std::atomic<KeepAwakeMode> g_keep_awake_mode{KeepAwakeMode::Active};
static std::atomic<uint64_t> g_power_ticks{0};
static std::atomic<uint64_t> g_power_last_us{0};
static std::atomic<uint64_t> g_heartbeat_last_us{0};
void power_tick_set(bool on) { g_power_tick_on.store(on, std::memory_order_release); }
void power_set_keep_awake_mode(KeepAwakeMode mode) { g_keep_awake_mode.store(mode, std::memory_order_release); }
uint64_t power_tick_count() { return g_power_ticks.load(); }
void power_tick(uint32_t min_interval_ms) {
    if (!g_power_tick_on.load(std::memory_order_relaxed)) return;
    const KeepAwakeMode mode = g_keep_awake_mode.load(std::memory_order_relaxed);
    const uint64_t now = now_us();
    const uint64_t last = g_power_last_us.load(std::memory_order_relaxed);
    if (last != 0 && now - last < (uint64_t)min_interval_ms * 1000u) return;
    g_power_last_us.store(now, std::memory_order_relaxed);
    // In Idle mode only prevent unattended auto-suspend so the OLED can still dim and turn off to avoid burn-in.
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
    if (mode == KeepAwakeMode::Active) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_OLED_OFF);       // the screen does not switch off
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_OLED_DIMMING);   // and does not dim first
    }
    g_power_ticks++;
}

static const int kMaxResumeHandlers = 8;
static ResumeHandler g_resume_handlers[kMaxResumeHandlers];
static std::atomic<uint32_t> g_suspends{0}, g_resumes{0};
static std::atomic<int> g_mhz_after_resume{0};
static std::atomic<uint64_t> g_last_resume_us{0};
static std::atomic<bool> g_pending_suspend{false};
static std::atomic<bool> g_pending_resume{false};
static std::atomic<uint32_t> g_pending_suspend_bits{0};
static std::atomic<uint32_t> g_pending_resume_bits{0};
static std::atomic<int> g_power_poll_lock{0};

void resume_handler_add(ResumeHandler h) {
    for (int i = 0; i < kMaxResumeHandlers; i++)
        if (!g_resume_handlers[i]) { g_resume_handlers[i] = h; return; }
}
static ResumeHandler g_resume_early_handlers[kMaxResumeHandlers];
static ResumeHandler g_suspend_handlers[kMaxResumeHandlers];
void resume_early_handler_add(ResumeHandler h) {
    for (int i = 0; i < kMaxResumeHandlers; i++)
        if (!g_resume_early_handlers[i]) { g_resume_early_handlers[i] = h; return; }
}
void suspend_handler_add(ResumeHandler h) {
    for (int i = 0; i < kMaxResumeHandlers; i++)
        if (!g_suspend_handlers[i]) { g_suspend_handlers[i] = h; return; }
}
PowerStats power_stats() {
    PowerStats p;
    p.suspends = g_suspends.load();
    p.resumes = g_resumes.load();
    p.mhz_after_resume = g_mhz_after_resume.load();
    return p;
}
void audio_note_resume();    // audio_vita.cpp
void audio_watchdog_poll();  // audio_vita.cpp

static const unsigned kPowerSuspendBits = SCE_POWER_CB_SYSTEM_SUSPEND | SCE_POWER_CB_APP_SUSPEND |
                                          SCE_POWER_CB_THERMAL_SUSPEND | SCE_POWER_CB_LOW_BATTERY_SUSPEND;
static const unsigned kPowerExplicitResumeBits = SCE_POWER_CB_SYSTEM_RESUME | SCE_POWER_CB_SYSTEM_RESUMING |
                                                 SCE_POWER_CB_APP_RESUME | SCE_POWER_CB_APP_RESUMING;
static std::atomic<uint64_t> g_power_reg_us{0};
static std::atomic<bool> g_saw_suspend{false};
static std::atomic<int> g_first_count{0};          // the callback's `count` at the first notification, logged once
static std::atomic<uint32_t> g_first_count_bits{0};
static std::atomic<bool> g_first_count_logged{false};

// What is done once after the console came back (the notification comes in several bits, one after the other: the first one counts).
static void do_resume() {
    const uint32_t n = g_resumes.fetch_add(1, std::memory_order_acq_rel) + 1u;
    sceKernelDelayThread(300000);   // let the system settle: the pad, the card and the audio device wake up
    clock_sync_wide();
    logf("resume %u: the console is back; re-checking the clock, core 3, the audio port and the disc image", (unsigned)n);
    const int measured_before = clock_measure_for_decision();
    bool arm_changed = false;
    {
        TbSpinGuard guard(g_arm_clock_lock);
        const int arm_req = g_arm_requested.load(std::memory_order_acquire);
        if (arm_req > 0) {
            const int before = scePowerGetArmClockFrequency();
            if (measured_before < 470 && measured_before < arm_req - 20) {
                int rc = scePowerSetArmClockFrequency(arm_req);
                if (rc < 0 && arm_req > 444 && scePowerGetArmClockFrequency() < 444) {
                    rc = scePowerSetArmClockFrequency(444);
                }
                arm_changed = true;
                logf("resume %u: the ARM clock was %d MHz (measured %d), asked for %d again (rc=0x%08X), now %d MHz",
                     (unsigned)n, before, measured_before, arm_req, (unsigned)rc, scePowerGetArmClockFrequency());
            } else {
                logf("resume %u: keeping ARM clock (reported %d MHz, measured %d MHz, floor %d MHz)",
                     (unsigned)n, before, measured_before, arm_req);
            }
        }
    }
    if (g_bus_requested > 0 && scePowerGetBusClockFrequency() != g_bus_requested) scePowerSetBusClockFrequency(g_bus_requested);
    if (g_gpu_requested > 0 && scePowerGetGpuClockFrequency() != g_gpu_requested) scePowerSetGpuClockFrequency(g_gpu_requested);
    if (g_xbar_requested > 0 && scePowerGetGpuXbarClockFrequency() != g_xbar_requested) scePowerSetGpuXbarClockFrequency(g_xbar_requested);
    const int mhz = arm_changed ? clock_measure_mhz() : measured_before;
    g_mhz_after_resume = mhz;
    logf("resume %u: the ARM core measures %d MHz (the system reports %d); core 3 %s", (unsigned)n, mhz, scePowerGetArmClockFrequency(),
         core3_reprobe() ? "usable" : "not in use");
    audio_note_resume();
    for (int i = 0; i < kMaxResumeHandlers; i++)
        if (g_resume_handlers[i]) g_resume_handlers[i]();
}

// Completely lock-free: ONLY sets atomic pending flags inside Sony's power callback.
static int power_callback(int, int count, int arg, void*) {
    const unsigned bits = (unsigned)arg;
    if (g_first_count.load(std::memory_order_relaxed) == 0) {
        g_first_count_bits.store(bits, std::memory_order_relaxed);
        g_first_count.store(count, std::memory_order_release);
    }
    static const PowerBitSets kSets{kPowerSuspendBits, kPowerExplicitResumeBits, SCE_POWER_CB_AFTER_SYSTEM_RESUME};
    const PowerEvent e = power_event(kSets, bits, (uint64_t)sceKernelGetProcessTimeWide(),
                                     g_power_reg_us.load(std::memory_order_acquire), g_saw_suspend.load(std::memory_order_acquire));

    if (e.suspend) {
        g_saw_suspend.store(true, std::memory_order_release);
        g_pending_suspend_bits.store(bits, std::memory_order_relaxed);
        g_pending_suspend.store(true, std::memory_order_release);
    }
    if (e.resume) {
        g_saw_suspend.store(false, std::memory_order_release);
        g_reseed_req.fetch_add(1u, std::memory_order_release);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
        if (infected_fastclock_note_resume != nullptr) infected_fastclock_note_resume();
#pragma GCC diagnostic pop
        g_pending_resume_bits.store(bits, std::memory_order_relaxed);
        g_pending_resume.store(true, std::memory_order_release);
    }
    return 0;
}

void power_poll_events() {
    if (g_first_count.load(std::memory_order_acquire) != 0 && !g_first_count_logged.exchange(true, std::memory_order_acq_rel))
        logf("power: first notification 0x%08X, count %d", (unsigned)g_first_count_bits.load(std::memory_order_relaxed),
             g_first_count.load(std::memory_order_relaxed));
    if (!g_pending_suspend.load(std::memory_order_acquire) &&
        !g_pending_resume.load(std::memory_order_acquire)) {
        return;
    }
    if (g_power_poll_lock.exchange(1, std::memory_order_acquire) != 0) return;
    if (g_pending_suspend.exchange(false, std::memory_order_acq_rel)) {
        const uint32_t bits = g_pending_suspend_bits.load(std::memory_order_relaxed);
        const uint32_t n = ++g_suspends;
        g_last_resume_us.store(0, std::memory_order_relaxed);
        logf("suspend %u: power callback 0x%08X", (unsigned)n, (unsigned)bits);
        for (int i = 0; i < kMaxResumeHandlers; i++)
            if (g_suspend_handlers[i]) g_suspend_handlers[i]();
    }
    if (g_pending_resume.exchange(false, std::memory_order_acq_rel)) {
        const uint32_t bits = g_pending_resume_bits.load(std::memory_order_relaxed);
        clock_sync_wide();
        // SYSTEM_RESUMING, SYSTEM_RESUME and APP_RESUME arrive within a moment of each other: one resume.
        const uint64_t now = now_us();
        const uint64_t last = g_last_resume_us.load(std::memory_order_relaxed);
        if (last == 0 || now - last > 3000000u) {
            // only an explicit resume opens the merge window: a merged suspend + after-resume must not swallow the real wake
            if ((bits & kPowerExplicitResumeBits) != 0u) g_last_resume_us.store(now, std::memory_order_relaxed);
            logf("resume: power callback 0x%08X", (unsigned)bits);
            for (int i = 0; i < kMaxResumeHandlers; i++)   // the guest's clock and power callbacks: before the settle time of do_resume()
                if (g_resume_early_handlers[i]) g_resume_early_handlers[i]();
            do_resume();
        }
    }
    g_power_poll_lock.store(0, std::memory_order_release);
}

static int power_thread_main(SceSize, void*) {
    const SceUID cb = sceKernelCreateCallback("infected-power", 0, power_callback, nullptr);
    if (cb < 0) {
        logf("power: sceKernelCreateCallback failed 0x%08X: suspend and resume are not handled", (unsigned)cb);
        return 0;
    }
    g_power_reg_us.store((uint64_t)sceKernelGetProcessTimeWide(), std::memory_order_release);
    const int rc = scePowerRegisterCallback(cb);
    logf("power: callback registered (rc=0x%08X): a resume re-checks the clock, core 3, the audio port and the disc image", (unsigned)rc);
    while (!g_shutting_down.load(std::memory_order_acquire)) {
        sceKernelDelayThreadCB(100000);   // callbacks run inside a callback-aware wait of the thread that made them
        if (g_shutting_down.load(std::memory_order_acquire)) break;
        power_poll_events();
        audio_watchdog_poll();
        if (g_power_tick_on.load(std::memory_order_relaxed) &&
            g_keep_awake_mode.load(std::memory_order_relaxed) == KeepAwakeMode::Active) {
            const uint64_t now = now_us();
            const uint64_t last_tick = g_power_last_us.load(std::memory_order_relaxed);
            const uint64_t last_hb = g_heartbeat_last_us.load(std::memory_order_relaxed);
            if ((last_tick == 0 || now - last_tick >= 4000000ull) &&
                (last_hb == 0 || now - last_hb >= 4000000ull)) {
                g_heartbeat_last_us.store(now, std::memory_order_relaxed);
                sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
                g_power_ticks++;
            }
        }
    }
    if (rc >= 0) scePowerUnregisterCallback(cb);
    sceKernelDeleteCallback(cb);
    return 0;
}

void power_callbacks_start() {
    static bool started = false;
    if (started) return;
    started = true;
    const int core = helper_core();
    const SceInt32 affinity = core == 3 ? kCpu3Mask : SCE_KERNEL_CPU_MASK_USER_2;
    const SceUID id = sceKernelCreateThread("plat-power", power_thread_main, prio_abs(20), 0x10000, 0, affinity, nullptr);
    if (id < 0 || sceKernelStartThread(id, 0, nullptr) < 0) logf("power: the callback thread did not start (0x%08X)", (unsigned)id);
    else reg_add(id, "plat-power", core, 20);
}

// ------------------------------------------------------------------------------------------------ lifecycle
bool init(const InitParams& p) {
    thread_register_self("main");
    clock_sync_wide();
    g_t0 = now_us();
    if (sceKernelCreateLwMutex(&g_log_mtx, "plat-log", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr) >= 0 ||
        sceKernelCreateLwMutex(&g_log_mtx, "plat-log", 0, 0, nullptr) >= 0) {
        g_log_mtx_ok = true;
    }
    if (sceKernelCreateLwMutex(&g_drain_mtx, "plat-log-drain", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr) >= 0 ||
        sceKernelCreateLwMutex(&g_drain_mtx, "plat-log-drain", 0, 0, nullptr) >= 0) {
        g_drain_mtx_ok = true;
    }
    bool ok = dir_make(Root::Data, "");
    if (p.log_file) {
        char full[256];
        path_resolve(Root::Data, p.log_file, full, sizeof(full));
        snprintf(g_log_path, sizeof(g_log_path), "%s", full);
        g_log_bytes = 0;
        g_log_capped = false;
        {   // keep the run before as log.1.txt (one generation); if boot_guard.txt is present from an unfinished run,
            // preserve log.txt as log.crash.txt first so crash evidence survives subsequent launches.
            char prev[264];
            char crash_path[268];
            const char* dot = strrchr(full, '.');
            const char* slash = strrchr(full, '/');
            const size_t stem = (dot && (!slash || dot > slash)) ? (size_t)(dot - full) : strlen(full);
            SceIoStat st_log;
            if (file_exists(Root::Data, "boot_guard.txt") && sceIoGetstat(full, &st_log) >= 0) {
                snprintf(crash_path, sizeof(crash_path), "%.*s.crash%s", (int)stem, full, full + stem);
                sceIoRemove(crash_path);
                sceIoRename(full, crash_path);
            }
            if (sceIoGetstat(full, &st_log) >= 0) {
                snprintf(prev, sizeof(prev), "%.*s.1%s", (int)stem, full, full + stem);
                sceIoRemove(prev);
                sceIoRename(full, prev);
            }
        }
        sceIoRemove(full);   // Vita3K ignores SCE_O_TRUNC: start from a really empty file
        g_log_fd = sceIoOpen(full, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        g_log_sync = p.log_sync_each_line;
    }
    logf("platform init: vita, data root %s, log %s (fd %d), flush_each_line=%d", kDataRoot, g_log_path[0] ? g_log_path : "(none)",
         (int)g_log_fd, (int)p.log_flush_each_line);
    if (!ok) logf("WARNING: could not create %s", kDataRoot);
    if (p.set_max_clocks) clocks_set_max();
    if (p.init_pad) {
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
        sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
    }
    return ok;
}

void shutdown() {
    g_shutting_down.store(true, std::memory_order_release);
    audio_close();
    // Do NOT unload infected_core3.skprx while background threads (vitaGL GC, ATRAC ahead worker, ISO cache) may still hold
    // CPU3 affinity or another core may be executing the kernel hook trampoline: leave the ~2 KiB kernel module resident
    // (the next start's core3_probe() reuses it cleanly, just like CapUnlocker).
    logf("platform shutdown");
    log_async_stop();   // the queue is written out before the file is closed
    log_lock();
    if (g_log_fd >= 0) { sceIoClose(g_log_fd); g_log_fd = -1; }
    log_unlock();
}

extern "C" void infected_mark_clean_exit(void) __attribute__((weak));
extern "C" unsigned infected_resume_generation(void) { return g_resumes.load(std::memory_order_acquire); }

void exit_process(int code) {
    (void)code;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
    if (infected_mark_clean_exit != nullptr) infected_mark_clean_exit();
#pragma GCC diagnostic pop
    sceKernelExitProcess(0);
    for (;;) {}
}

}  // namespace plat
