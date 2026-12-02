// vita_diag_tstat.cpp - Zero-hook tstat / corebusy / LW-mutex lock-namer, opt-in 1 ms ForVM sampler,
// and zero-malloc crash stack walker for PS Vita.
#include "vita_diag_tstat.h"

#if defined(__vita__)

#include "platform.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

extern "C" {

struct InfectedLwMutexInfo {
    SceSize size;
    SceUID uid;
    char name[32];
    SceUInt32 attr;
    void* pWork;
    SceInt32 initCount;
    SceInt32 currentCount;
    SceUID currentOwnerId;
    SceInt32 numWaitThreads;
};
static_assert(sizeof(InfectedLwMutexInfo) == 64, "InfectedLwMutexInfo size");

// Exported by libSceLibKernel_stub.a (always linked), missing from VitaSDK headers.
int sceKernelGetLwMutexInfoById(SceUID id, InfectedLwMutexInfo* info);

// Weak-linked ForVM calls: available when SceKernelThreadMgr_stub is linked (and CapUnlocker is active).
__attribute__((weak)) int sceKernelSuspendThreadForVM(SceUID thid);
__attribute__((weak)) int sceKernelResumeThreadForVM(SceUID thid);
__attribute__((weak)) int sceKernelGetThreadContextForVM(SceUID thid, void* cpuRegisters, void* vfpRegisters);

// Weak cross-TU anchors for offline ASLR slide recovery.
__attribute__((weak)) void lean_init_hooks_from_env(void);
__attribute__((weak)) void pk_guest_call(uint32_t pc);

}  // extern "C"

namespace {

constexpr int kCpu3Mask = 0x00080000;
constexpr int kTstatPrio = 0x1000011E;  // priority 190 (0x10000100 + 30), NEVER prio 64
constexpr int kMaxThreads = 48;
constexpr int kMaxWaits = 8;
constexpr uint32_t kWaitTypeLwMutex = 0x100000u;

bool env_bool(const char* key, bool fallback = false) {
    const char* v = std::getenv(key);
    if (!v || !*v) return fallback;
    if (!std::strcmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false")) return false;
    return true;
}

long env_long(const char* key, long fallback) {
    const char* v = std::getenv(key);
    if (!v || !*v) return fallback;
    char* end = nullptr;
    const long r = std::strtol(v, &end, 0);
    return end == v ? fallback : r;
}

void safe_copy(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strnlen(src, cap - 1);
    if (n) std::memcpy(dst, src, n);
    dst[n] = '\0';
}

int diag_helper_mask() {
    return plat::core3_usable() ? kCpu3Mask : SCE_KERNEL_CPU_MASK_USER_2;
}

// --------------------------------------------------------------------------- shared zero-hook thread registry
struct WaitBucket {
    uint32_t type = 0;
    SceUID id = 0;
    uint32_t count = 0;
};

struct TrackedThread {
    std::atomic<int> tid{0};
    std::atomic<bool> exited{false};
    char name[32] = {};
    // tstat window counters (owned by tstat thread only)
    uint32_t n = 0;
    uint32_t run = 0;
    uint32_t rdy = 0;
    uint32_t wait = 0;
    uint32_t other = 0;
    uint32_t crun[4] = {};
    uint32_t crdy[4] = {};
    WaitBucket waits[kMaxWaits] = {};
    uint64_t prev_run_clocks = 0;
    int last_prio = 0;
    int last_mask = 0;
};

TrackedThread g_threads[kMaxThreads];
std::atomic<int> g_thread_count{0};
std::atomic<SceUID> g_self_tstat_tid{-1};
std::atomic<SceUID> g_self_sampler_tid{-1};
std::atomic<bool> g_init_done{false};
std::atomic<bool> g_stop_req{false};

bool is_diag_internal_name(const char* name) {
    if (!name) return false;
    return std::strcmp(name, "infected_tstat") == 0 || std::strcmp(name, "infected_samp") == 0 ||
           std::strcmp(name, "infected_pgo") == 0 || std::strcmp(name, "tstat_cal") == 0 ||
           std::strcmp(name, "core3-probe") == 0 || std::strcmp(name, "async-log") == 0;
}

void register_thread_tid(int tid, const char* hint_name) {
    if (tid <= 0) return;
    if (tid == g_self_tstat_tid.load(std::memory_order_relaxed) ||
        tid == g_self_sampler_tid.load(std::memory_order_relaxed)) {
        return;
    }
    const int cur_n = g_thread_count.load(std::memory_order_acquire);
    const int lim = cur_n < kMaxThreads ? cur_n : kMaxThreads;
    for (int i = 0; i < lim; ++i) {
        if (g_threads[i].tid.load(std::memory_order_acquire) == tid) {
            if (hint_name && *hint_name && !g_threads[i].name[0]) {
                safe_copy(g_threads[i].name, sizeof(g_threads[i].name), hint_name);
            }
            return;
        }
    }
    // Reuse an exited and drained slot if full, or claim a fresh slot.
    int slot = -1;
    if (cur_n < kMaxThreads) {
        const int idx = g_thread_count.fetch_add(1, std::memory_order_acq_rel);
        if (idx < kMaxThreads) slot = idx;
    }
    if (slot < 0) {
        for (int i = 0; i < kMaxThreads; ++i) {
            if (g_threads[i].tid.load(std::memory_order_acquire) == 0) {
                int zero = 0;
                if (g_threads[i].tid.compare_exchange_strong(zero, -1, std::memory_order_acq_rel)) {
                    slot = i;
                    break;
                }
            }
        }
    }
    if (slot < 0) return;

    TrackedThread& t = g_threads[slot];
    t.exited.store(false, std::memory_order_relaxed);
    t.n = t.run = t.rdy = t.wait = t.other = 0;
    for (int c = 0; c < 4; ++c) t.crun[c] = t.crdy[c] = 0;
    for (int w = 0; w < kMaxWaits; ++w) t.waits[w] = WaitBucket{};
    t.prev_run_clocks = 0;
    t.last_prio = 0;
    t.last_mask = 0;
    if (hint_name && *hint_name) {
        safe_copy(t.name, sizeof(t.name), hint_name);
    } else {
        SceKernelThreadInfo ti{};
        ti.size = sizeof(ti);
        if (sceKernelGetThreadInfo(tid, &ti) == 0) {
            safe_copy(t.name, sizeof(t.name), ti.name);
            t.prev_run_clocks = static_cast<uint64_t>(ti.runClocks);
        } else {
            std::snprintf(t.name, sizeof(t.name), "tid_%x", static_cast<unsigned>(tid));
        }
    }
    t.tid.store(tid, std::memory_order_release);
}

void mark_thread_exited(int tid) {
    if (tid <= 0) return;
    const int n = g_thread_count.load(std::memory_order_acquire);
    const int lim = n < kMaxThreads ? n : kMaxThreads;
    for (int i = 0; i < lim; ++i) {
        if (g_threads[i].tid.load(std::memory_order_acquire) == tid) {
            g_threads[i].exited.store(true, std::memory_order_release);
            return;
        }
    }
}

int thread_event_handler(SceInt32 type, SceUID threadId, SceInt32, void*) {
    if (type == SCE_KERNEL_THREAD_EVENT_TYPE_START) {
        register_thread_tid(threadId, nullptr);
    } else if (type == SCE_KERNEL_THREAD_EVENT_TYPE_EXIT) {
        mark_thread_exited(threadId);
    }
    return 0;
}

void discover_existing_threads() {
    const SceUID self = sceKernelGetThreadId();
    register_thread_tid(self, nullptr);

    // Scan the local UID window around self so threads created before diag init (main, async-log, etc.) are tracked.
    const uint32_t base = static_cast<uint32_t>(self) & ~0xFFFFu;
    const uint32_t end_off = ((static_cast<uint32_t>(self) & 0xFFFFu) + 0x400u) & 0xFFFFu;
    for (uint32_t off = 1; off <= end_off; ++off) {
        const SceUID uid = static_cast<SceUID>(base | off);
        if (sceKernelGetThreadmgrUIDClass(uid) == SCE_KERNEL_TMID_Thread) {
            SceKernelThreadInfo ti{};
            ti.size = sizeof(ti);
            if (sceKernelGetThreadInfo(uid, &ti) == 0) {
                register_thread_tid(uid, ti.name);
            }
        }
    }

    // Note: VitaSDK's header mis-declares sceKernelGetThreadRunStatus(thid, status) whereas retail
    // SceLibKernel expects only (status), causing a data abort on r0=thid. The UID window scan above
    // plus the sceKernelRegisterThreadEventHandler callback already discover all existing and new threads.
}

void poll_running_threads() {
    // Thread discovery is handled by discover_existing_threads() + thread_event_handler().
}

// --------------------------------------------------------------------------- tstat + corebusy + LW mutex namer
SceUID g_tstat_thread = -1;
SceUID g_event_handler_uid = -1;

void tstat_sample_one(TrackedThread& t, uint32_t core_busy[4]) {
    const int tid = t.tid.load(std::memory_order_acquire);
    if (tid <= 0) return;
    if (tid == g_self_tstat_tid.load(std::memory_order_relaxed) ||
        tid == g_self_sampler_tid.load(std::memory_order_relaxed)) {
        return;
    }

    SceKernelThreadInfo ti{};
    ti.size = sizeof(ti);
    if (sceKernelGetThreadInfo(tid, &ti) != 0) {
        t.exited.store(true, std::memory_order_release);
        return;
    }
    if (ti.name[0]) safe_copy(t.name, sizeof(t.name), ti.name);
    t.last_prio = ti.currentPriority;
    t.last_mask = ti.currentCpuAffinityMask;

    if (ti.status & (SCE_THREAD_DORMANT | SCE_THREAD_DEAD | SCE_THREAD_DELETED | SCE_THREAD_STANDBY)) {
        if (ti.status & (SCE_THREAD_DEAD | SCE_THREAD_DELETED)) {
            t.exited.store(true, std::memory_order_release);
        }
        return;
    }

    ++t.n;
    if (ti.status & SCE_THREAD_RUNNING) {
        ++t.run;
        const int c = ti.currentCpuId & 3;
        ++t.crun[c];
        ++core_busy[c];
    } else if (ti.status & SCE_THREAD_READY) {
        ++t.rdy;
        const int c = ti.currentCpuId & 3;
        ++t.crdy[c];
    } else if (ti.status & SCE_THREAD_WAITING) {
        ++t.wait;
        int idx = -1;
        for (int k = 0; k < kMaxWaits; ++k) {
            if (t.waits[k].count && t.waits[k].type == ti.waitType && t.waits[k].id == ti.waitId) {
                idx = k;
                break;
            }
        }
        if (idx < 0) {
            idx = 0;
            for (int k = 1; k < kMaxWaits; ++k) {
                if (t.waits[k].count < t.waits[idx].count) idx = k;
            }
            t.waits[idx].type = ti.waitType;
            t.waits[idx].id = ti.waitId;
            t.waits[idx].count = 0;
        }
        ++t.waits[idx].count;
    } else {
        ++t.other;
    }
}

void describe_wait_object(uint32_t wait_type, SceUID wait_id, char* out, size_t cap) {
    if (wait_type == kWaitTypeLwMutex) {
        InfectedLwMutexInfo lmi{};
        lmi.size = sizeof(lmi);
        int rc = sceKernelGetLwMutexInfoById(wait_id, &lmi);
        if (rc < 0) {
            // Fallback in case a firmware/emulator expects 60 bytes without pWork.
            std::memset(&lmi, 0, sizeof(lmi));
            lmi.size = sizeof(lmi) - sizeof(void*);
            rc = sceKernelGetLwMutexInfoById(wait_id, &lmi);
        }
        if (rc >= 0) {
            lmi.name[sizeof(lmi.name) - 1] = '\0';
            char owner_name[32] = "-";
            if (lmi.currentOwnerId > 0) {
                SceKernelThreadInfo oi{};
                oi.size = sizeof(oi);
                if (sceKernelGetThreadInfo(lmi.currentOwnerId, &oi) == 0 && oi.name[0]) {
                    safe_copy(owner_name, sizeof(owner_name), oi.name);
                } else {
                    std::snprintf(owner_name, sizeof(owner_name), "0x%x", static_cast<unsigned>(lmi.currentOwnerId));
                }
            }
            std::snprintf(out, cap, "lwmutex '%s' owner=%s(0x%x) cnt=%d waiters=%d",
                          lmi.name[0] ? lmi.name : "?", owner_name, static_cast<unsigned>(lmi.currentOwnerId),
                          static_cast<int>(lmi.currentCount), static_cast<int>(lmi.numWaitThreads));
            return;
        }
    }

    SceKernelSemaInfo si{};
    si.size = sizeof(si);
    if (sceKernelGetSemaInfo(wait_id, &si) == 0) {
        si.name[sizeof(si.name) - 1] = '\0';
        std::snprintf(out, cap, "sema '%s' cnt=%d waiters=%d", si.name[0] ? si.name : "?", si.currentCount, si.numWaitThreads);
        return;
    }

    SceKernelMutexInfo mi{};
    mi.size = sizeof(mi);
    if (sceKernelGetMutexInfo(wait_id, &mi) == 0) {
        mi.name[sizeof(mi.name) - 1] = '\0';
        char owner_name[32] = "-";
        if (mi.currentOwnerId > 0) {
            SceKernelThreadInfo oi{};
            oi.size = sizeof(oi);
            if (sceKernelGetThreadInfo(mi.currentOwnerId, &oi) == 0 && oi.name[0]) {
                safe_copy(owner_name, sizeof(owner_name), oi.name);
            }
        }
        std::snprintf(out, cap, "mutex '%s' owner=%s(0x%x) waiters=%d",
                      mi.name[0] ? mi.name : "?", owner_name, static_cast<unsigned>(mi.currentOwnerId), mi.numWaitThreads);
        return;
    }

    SceKernelEventFlagInfo ei{};
    ei.size = sizeof(ei);
    if (sceKernelGetEventFlagInfo(wait_id, &ei) == 0) {
        ei.name[sizeof(ei.name) - 1] = '\0';
        std::snprintf(out, cap, "evf '%s' pat=0x%x waiters=%d",
                      ei.name[0] ? ei.name : "?", static_cast<unsigned>(ei.currentPattern), ei.numWaitThreads);
        return;
    }

    std::snprintf(out, cap, "type=0x%x", static_cast<unsigned>(wait_type));
}

void format_core_mask(int mask, char* out, size_t cap) {
    size_t k = 0;
    for (int c = 0; c < 4 && k + 1 < cap; ++c) {
        if (mask & (0x10000 << c)) out[k++] = static_cast<char>('0' + c);
    }
    if (k == 0 && cap >= 2) out[k++] = '?';
    out[k] = '\0';
}

void tstat_flush_window(uint32_t ticks, uint32_t core_busy[4], uint64_t dt_us) {
    if (ticks == 0) return;
    const double cd = 100.0 / static_cast<double>(ticks);
    plat::logf("corebusy: c0 %.0f%% c1 %.0f%% c2 %.0f%% c3 %.0f%% (n=%u, dt=%u ms)",
               core_busy[0] * cd, core_busy[1] * cd, core_busy[2] * cd, core_busy[3] * cd,
               static_cast<unsigned>(ticks), static_cast<unsigned>(dt_us / 1000ull));

    const int n = g_thread_count.load(std::memory_order_acquire);
    const int lim = n < kMaxThreads ? n : kMaxThreads;
    for (int i = 0; i < lim; ++i) {
        TrackedThread& t = g_threads[i];
        const int tid = t.tid.load(std::memory_order_acquire);
        if (tid <= 0) continue;

        if (t.n > 0) {
            const double d = 100.0 / static_cast<double>(t.n);
            char mask_s[8];
            format_core_mask(t.last_mask, mask_s, sizeof(mask_s));

            uint64_t cur_clk = t.prev_run_clocks;
            SceKernelThreadInfo ti{};
            ti.size = sizeof(ti);
            if (sceKernelGetThreadInfo(tid, &ti) == 0) cur_clk = static_cast<uint64_t>(ti.runClocks);
            const unsigned clk_pct = dt_us ? static_cast<unsigned>((cur_clk - t.prev_run_clocks) * 100ull / dt_us) : 0u;
            t.prev_run_clocks = cur_clk;

            char line[768];
            int pos = std::snprintf(
                line, sizeof(line),
                "tstat %-20s (0x%08x c%s p%d cpu=%u%%): run %.0f%% ready %.0f%% wait %.0f%% [c0:%.0f c1:%.0f c2:%.0f c3:%.0f]",
                t.name, static_cast<unsigned>(tid), mask_s, t.last_prio, clk_pct,
                t.run * d, t.rdy * d, t.wait * d,
                t.crun[0] * d, t.crun[1] * d, t.crun[2] * d, t.crun[3] * d);

            if (pos > 0 && static_cast<size_t>(pos) + 128 < sizeof(line) && t.wait > 0) {
                bool first_wait = true;
                for (int k = 0; k < kMaxWaits; ++k) {
                    if (t.waits[k].count * 100u < t.n) continue;  // >= 1%
                    char desc[160];
                    describe_wait_object(t.waits[k].type, t.waits[k].id, desc, sizeof(desc));
                    const int left = static_cast<int>(sizeof(line)) - pos;
                    if (left <= 48) break;
                    const int wrote = std::snprintf(
                        line + pos, static_cast<size_t>(left),
                        "%s [0x%x %s %.0f%%]",
                        first_wait ? " waits:" : "",
                        static_cast<unsigned>(t.waits[k].id), desc, t.waits[k].count * d);
                    if (wrote > 0) pos += wrote < left ? wrote : (left - 1);
                    first_wait = false;
                }
            }
            plat::logf("%s", line);
        }

        // Reset counters for next 5 s window; retire exited threads.
        t.n = t.run = t.rdy = t.wait = t.other = 0;
        for (int c = 0; c < 4; ++c) t.crun[c] = t.crdy[c] = 0;
        for (int w = 0; w < kMaxWaits; ++w) t.waits[w] = WaitBucket{};
        if (t.exited.load(std::memory_order_acquire)) {
            t.tid.store(0, std::memory_order_release);
        }
    }
}

int tstat_thread_main(SceSize, void*) {
    g_self_tstat_tid.store(sceKernelGetThreadId(), std::memory_order_release);
    uint64_t win_start = sceKernelGetProcessTimeWide();
    uint64_t last_poll = win_start;
    uint32_t ticks = 0;
    uint32_t core_busy[4] = {};

    while (!g_stop_req.load(std::memory_order_acquire)) {
        sceKernelDelayThread(1000);
        const uint64_t now = sceKernelGetProcessTimeWide();
        if (now - last_poll >= 250000ull) {
            poll_running_threads();
            last_poll = now;
        }
        const int n = g_thread_count.load(std::memory_order_acquire);
        const int lim = n < kMaxThreads ? n : kMaxThreads;
        for (int i = 0; i < lim; ++i) {
            tstat_sample_one(g_threads[i], core_busy);
        }
        ++ticks;
        if (now - win_start >= 5000000ull) {
            tstat_flush_window(ticks, core_busy, now - win_start);
            ticks = 0;
            for (int c = 0; c < 4; ++c) core_busy[c] = 0;
            win_start = now;
        }
    }
    if (ticks > 0) {
        const uint64_t now = sceKernelGetProcessTimeWide();
        tstat_flush_window(ticks, core_busy, now - win_start);
    }
    return 0;
}

// --------------------------------------------------------------------------- ForVM 1 ms PC/LR sampling profiler
constexpr int kSampMaxSlots = 16;
constexpr int kSampMaxAnchors = 4;
constexpr int kSampMaxSegs = 32;
constexpr uint32_t kHistCap = 65536u;

struct BinAnchor {
    uint32_t addr;
    char name[28];
};
struct BinSeg {
    uint32_t base;
    uint32_t size;
    char name[24];
};
struct BinSlot {
    uint32_t uid;
    uint32_t used;
    uint32_t entry;
    uint32_t stops;
    uint32_t holdUs;
    uint32_t holdMaxUs;
    uint32_t fails;
    char name[20];
};
struct BinHeader {
    char magic[8];
    uint32_t version, index, periodUs, intervalMs, windowMs, textBase, textSize, nEntries, dropped;
    uint32_t runSamples, waitSamples, failed, pcWord, lrWord, nSegs, nAnchors;
    char stage[48];
    BinAnchor anchors[kSampMaxAnchors];
    BinSeg segs[kSampMaxSegs];
    BinSlot slots[kSampMaxSlots];
};
struct BinEntry {
    uint32_t pc;
    uint32_t lr;
    uint32_t meta;
    uint32_t count;
};
static_assert(sizeof(BinAnchor) == 32 && sizeof(BinSeg) == 32 && sizeof(BinSlot) == 48 && sizeof(BinEntry) == 16,
              "sampler binary record sizes");
static_assert(sizeof(BinHeader) == 8 + 16 * 4 + 48 + kSampMaxAnchors * 32 + kSampMaxSegs * 32 + kSampMaxSlots * 48,
              "sampler binary header layout");

struct HistTable {
    BinEntry* entries = nullptr;
    uint32_t cap = 0;
    uint32_t used = 0;
    uint32_t dropped = 0;

    void init(BinEntry* mem, uint32_t c) {
        entries = mem;
        cap = c;
        used = 0;
        dropped = 0;
        if (entries) std::memset(entries, 0, sizeof(BinEntry) * cap);
    }

    void add(uint32_t pc, uint32_t lr, uint32_t meta) {
        if (!cap || !entries) return;
        uint32_t idx = ((pc * 0x9e3779b1u) ^ (lr * 0x85ebca6bu) ^ (meta * 0xc2b2ae35u)) >> 7 & (cap - 1u);
        for (uint32_t probe = 0; probe < 64u; ++probe, idx = (idx + 1u) & (cap - 1u)) {
            BinEntry& e = entries[idx];
            if (e.count && e.pc == pc && e.lr == lr && e.meta == meta) {
                ++e.count;
                return;
            }
            if (!e.count) {
                if (used >= cap - cap / 8u) break;
                e.pc = pc;
                e.lr = lr;
                e.meta = meta;
                e.count = 1;
                ++used;
                return;
            }
        }
        ++dropped;
    }
};

std::atomic<bool> g_cal_spin{true};
std::atomic<SceUID> g_cal_tid{-1};

__attribute__((noinline)) void cal_spin() {
    while (g_cal_spin.load(std::memory_order_relaxed)) {
        __asm__ volatile("" ::: "memory");
    }
}

__attribute__((noinline)) int cal_entry(SceSize, void*) {
    g_cal_tid.store(sceKernelGetThreadId(), std::memory_order_relaxed);
    cal_spin();
    __asm__ volatile("" ::: "memory");
    return 0;
}

uint32_t code_addr(const void* fn) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fn)) & ~1u;
}

bool within_range(uint32_t word, uint32_t base, uint32_t size) {
    return ((word & ~1u) - base) < size;
}

uint32_t collect_anchors(BinAnchor* out, int max_anchors) {
    struct AnchorDef {
        const char* name;
        const void* ptr;
    };
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
    const AnchorDef defs[] = {
        {"infected_diag_init", reinterpret_cast<const void*>(&infected_diag_init)},
        {"_ZN4plat6now_usEv", reinterpret_cast<const void*>(&plat::now_us)},
        {"pk_guest_call", reinterpret_cast<const void*>(&pk_guest_call)},
        {"lean_init_hooks_from_env", reinterpret_cast<const void*>(&lean_init_hooks_from_env)},
    };
#pragma GCC diagnostic pop
    int n = 0;
    for (const AnchorDef& d : defs) {
        if (n >= max_anchors || !d.ptr) continue;
        out[n].addr = code_addr(d.ptr);
        safe_copy(out[n].name, sizeof(out[n].name), d.name);
        ++n;
    }
    return static_cast<uint32_t>(n);
}

uint32_t collect_segments(BinSeg* out, int max_segs, uint32_t* text_base, uint32_t* text_size) {
    *text_base = 0;
    *text_size = 0;
    const uint32_t me = code_addr(reinterpret_cast<const void*>(&infected_diag_init));
    SceUID ids[64];
    SceSize n = 64;
    if (sceKernelGetModuleList(0xFF, ids, &n) < 0) return 0;
    int k = 0;
    for (SceSize i = 0; i < n; ++i) {
        SceKernelModuleInfo mi{};
        mi.size = sizeof(mi);
        if (sceKernelGetModuleInfo(ids[i], &mi) < 0) continue;
        for (int s = 0; s < 4; ++s) {
            const uint32_t base = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mi.segments[s].vaddr));
            const uint32_t memsz = mi.segments[s].memsz;
            if (!memsz) continue;
            if (me - base < memsz) {
                *text_base = base;
                *text_size = memsz;
            }
            if (k < max_segs) {
                out[k].base = base;
                out[k].size = memsz;
                std::snprintf(out[k].name, sizeof(out[k].name), "%.20s:%d", mi.module_name, s);
                ++k;
            }
        }
    }
    return static_cast<uint32_t>(k);
}

bool write_sampler_bin(const char* path, BinHeader& hdr, const HistTable& hist) {
    hdr.nEntries = hist.used;
    hdr.dropped = hist.dropped;

    char part[160];
    std::snprintf(part, sizeof(part), "%s.part", path);
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/infected", 0777);

    const SceUID fd = sceIoOpen(part, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return false;

    bool ok = sceIoWrite(fd, &hdr, sizeof(hdr)) == static_cast<SceSSize>(sizeof(hdr));
    if (ok && hist.entries) {
        BinEntry batch[256];
        uint32_t nb = 0;
        for (uint32_t i = 0; i < hist.cap; ++i) {
            if (!hist.entries[i].count) continue;
            batch[nb++] = hist.entries[i];
            if (nb == 256u) {
                const SceSize bytes = static_cast<SceSize>(nb * sizeof(BinEntry));
                if (sceIoWrite(fd, batch, bytes) != static_cast<SceSSize>(bytes)) {
                    ok = false;
                    break;
                }
                nb = 0;
            }
        }
        if (ok && nb > 0) {
            const SceSize bytes = static_cast<SceSize>(nb * sizeof(BinEntry));
            if (sceIoWrite(fd, batch, bytes) != static_cast<SceSSize>(bytes)) ok = false;
        }
    }
    sceIoSyncByFd(fd, 0);
    sceIoClose(fd);
    if (!ok) {
        sceIoRemove(part);
        return false;
    }
    sceIoRemove(path);
    if (sceIoRename(part, path) < 0) {
        return false;
    }
    return true;
}

struct SamplerFilter {
    int n_tok = 0;
    char tok[8][24] = {};
    bool match_all = true;

    void parse(const char* s) {
        n_tok = 0;
        match_all = false;
        if (!s || !*s) {
            match_all = true;
            return;
        }
        while (*s && n_tok < 8) {
            while (*s == ',' || *s == ' ') ++s;
            const char* b = s;
            while (*s && *s != ',') ++s;
            const char* e = s;
            while (e > b && e[-1] == ' ') --e;
            const size_t len = static_cast<size_t>(e - b);
            if (!len || len >= sizeof(tok[0])) continue;
            std::memcpy(tok[n_tok], b, len);
            tok[n_tok][len] = '\0';
            if (std::strcmp(tok[n_tok], "all") == 0) match_all = true;
            ++n_tok;
        }
        if (n_tok == 0) match_all = true;
    }

    bool matches(const char* name) const {
        if (match_all) return true;
        if (!name || !*name) return false;
        for (int i = 0; i < n_tok; ++i) {
            const size_t l = std::strlen(tok[i]);
            if (std::strncmp(name, tok[i], l) == 0) return true;
        }
        return false;
    }
};

SceUID g_sampler_thread = -1;
std::atomic<bool> g_sampler_done{false};

int sampler_thread_main(SceSize, void*) {
    g_self_sampler_tid.store(sceKernelGetThreadId(), std::memory_order_release);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
    if (!sceKernelSuspendThreadForVM || !sceKernelResumeThreadForVM || !sceKernelGetThreadContextForVM) {
        plat::logf("sampler: ForVM symbols not linked (link SceKernelThreadMgr_stub + -u sceKernelSuspendThreadForVM/-u sceKernelResumeThreadForVM/-u sceKernelGetThreadContextForVM); not sampling");
        g_sampler_done.store(true, std::memory_order_release);
        return 0;
    }
#pragma GCC diagnostic pop

    // Calibrate context layout on a known spinning thread.
    g_cal_spin.store(true, std::memory_order_release);
    g_cal_tid.store(-1, std::memory_order_release);
    const SceUID cal_th = sceKernelCreateThread("tstat_cal", cal_entry, 0x10000100, 16 * 1024, 0,
                                                SCE_KERNEL_CPU_MASK_USER_1, nullptr);
    if (cal_th < 0 || sceKernelStartThread(cal_th, 0, nullptr) < 0) {
        if (cal_th >= 0) sceKernelDeleteThread(cal_th);
        plat::logf("sampler: calibration thread could not start; not sampling");
        g_sampler_done.store(true, std::memory_order_release);
        return 0;
    }
    for (int i = 0; i < 50 && g_cal_tid.load(std::memory_order_acquire) < 0; ++i) sceKernelDelayThread(2000);
    const SceUID spin_tid = g_cal_tid.load(std::memory_order_acquire);
    sceKernelDelayThread(5000);

    alignas(8) uint32_t cpu_buf[128] = {};
    alignas(8) uint32_t vfp_buf[128] = {};
    uint32_t cpu_bytes = 0, vfp_bytes = 0;
    int pc_word = -1, lr_word = -1;
    bool calibrated = false;

    const int susp0 = (spin_tid >= 0) ? sceKernelSuspendThreadForVM(spin_tid) : -1;
    if (susp0 < 0) {
        plat::logf("sampler: ForVM calls refused (0x%08x, CapUnlocker required); not sampling",
                   static_cast<unsigned>(susp0));
    } else {
        int probe_rc = -1;
        const uint32_t vfp_sizes[2] = {0u, 268u};
        for (uint32_t vfp : vfp_sizes) {
            for (uint32_t cpu = 4u; cpu <= sizeof(cpu_buf); cpu += 4u) {
                cpu_buf[0] = cpu;
                if (vfp) vfp_buf[0] = vfp;
                probe_rc = sceKernelGetThreadContextForVM(spin_tid, cpu_buf, vfp ? vfp_buf : nullptr);
                if (probe_rc >= 0) {
                    cpu_bytes = cpu;
                    vfp_bytes = vfp;
                    break;
                }
            }
            if (probe_rc >= 0) break;
        }
        sceKernelResumeThreadForVM(spin_tid);

        if (probe_rc >= 0) {
            const uint32_t spin_fn = code_addr(reinterpret_cast<const void*>(&cal_spin));
            const uint32_t entry_fn = code_addr(reinterpret_cast<const void*>(&cal_entry));
            uint32_t seen_pc = ~0u, seen_lr = ~0u;
            int got = 0;
            for (int k = 0; k < 5; ++k) {
                if (sceKernelSuspendThreadForVM(spin_tid) < 0) break;
                cpu_buf[0] = cpu_bytes;
                if (vfp_bytes) vfp_buf[0] = vfp_bytes;
                const int rr = sceKernelGetThreadContextForVM(spin_tid, cpu_buf, vfp_bytes ? vfp_buf : nullptr);
                sceKernelResumeThreadForVM(spin_tid);
                if (rr < 0) break;
                uint32_t pc_mask = 0, lr_mask = 0;
                for (uint32_t w = 1; w < cpu_bytes / 4u && w < 32u; ++w) {
                    if (within_range(cpu_buf[w], spin_fn, 96u)) pc_mask |= 1u << w;
                    if (within_range(cpu_buf[w], entry_fn, 256u)) lr_mask |= 1u << w;
                }
                seen_pc &= pc_mask;
                seen_lr &= lr_mask;
                ++got;
                sceKernelDelayThread(1500);
            }
            if (got == 5 && seen_pc) {
                pc_word = __builtin_ctz(seen_pc);
                seen_lr &= ~(1u << pc_word);
                lr_word = seen_lr ? __builtin_ctz(seen_lr) : -1;
                calibrated = true;
                plat::logf("sampler: calibrated (cpu=%uB vfp=%uB pc_word=%d lr_word=%d)",
                           static_cast<unsigned>(cpu_bytes), static_cast<unsigned>(vfp_bytes), pc_word, lr_word);
            } else {
                plat::logf("sampler: calibration failed (got=%d cpu=%uB seen_pc=0x%x)",
                           got, static_cast<unsigned>(cpu_bytes), static_cast<unsigned>(seen_pc));
            }
        } else {
            plat::logf("sampler: sceKernelGetThreadContextForVM failed (0x%08x); not sampling",
                       static_cast<unsigned>(probe_rc));
        }
    }

    g_cal_spin.store(false, std::memory_order_release);
    SceUInt wait_us = 1000000;
    sceKernelWaitThreadEnd(cal_th, nullptr, &wait_us);
    sceKernelDeleteThread(cal_th);

    if (!calibrated) {
        g_sampler_done.store(true, std::memory_order_release);
        return 0;
    }

    BinEntry* storage = static_cast<BinEntry*>(std::malloc(sizeof(BinEntry) * kHistCap));
    if (!storage) {
        plat::logf("sampler: out of memory for %u KiB histogram", static_cast<unsigned>(sizeof(BinEntry) * kHistCap / 1024u));
        g_sampler_done.store(true, std::memory_order_release);
        return 0;
    }
    HistTable hist;
    hist.init(storage, kHistCap);

    long period_l = env_long("INFECTED_SAMPLER_US", 1000);
    if (period_l < 250) period_l = 250;
    if (period_l > 20000) period_l = 20000;
    const uint32_t period_us = static_cast<uint32_t>(period_l);

    long sec_l = env_long("INFECTED_SAMPLER_SEC", 60);
    if (sec_l < 1) sec_l = 1;
    if (sec_l > 600) sec_l = 600;
    const uint32_t window_sec = static_cast<uint32_t>(sec_l);

    long delay_l = env_long("INFECTED_SAMPLER_DELAY_SEC", 0);
    if (delay_l < 0) delay_l = 0;
    if (delay_l > 3600) delay_l = 3600;
    const uint32_t delay_sec = static_cast<uint32_t>(delay_l);

    long dump_l = env_long("INFECTED_SAMPLER_SECS", 20);
    if (dump_l < 0) dump_l = 0;
    if (dump_l > 3600) dump_l = 3600;
    const uint32_t dump_secs = static_cast<uint32_t>(dump_l);

    char out_path[140] = "ux0:data/infected/sampler.bin";
    if (const char* p = std::getenv("INFECTED_SAMPLER_FILE")) {
        if (*p) safe_copy(out_path, sizeof(out_path), p);
    }

    SamplerFilter filter;
    filter.parse(std::getenv("INFECTED_SAMPLER_THREADS"));

    plat::logf("sampler: armed period=%u us window=%u s delay=%u s dump=%u s out=%s",
               static_cast<unsigned>(period_us), static_cast<unsigned>(window_sec),
               static_cast<unsigned>(delay_sec), static_cast<unsigned>(dump_secs), out_path);

    const uint64_t armed_us = sceKernelGetProcessTimeWide();
    while (!g_stop_req.load(std::memory_order_acquire) &&
           sceKernelGetProcessTimeWide() - armed_us < static_cast<uint64_t>(delay_sec) * 1000000ull) {
        sceKernelDelayThread(10000);
    }

    if (!g_stop_req.load(std::memory_order_acquire)) {
        BinHeader hdr{};
        std::memcpy(hdr.magic, "IFSAMP01", 8);
        hdr.version = 1;
        hdr.periodUs = period_us;
        hdr.pcWord = static_cast<uint32_t>(pc_word);
        hdr.lrWord = static_cast<uint32_t>(lr_word);
        safe_copy(hdr.stage, sizeof(hdr.stage), "run");
        hdr.nAnchors = collect_anchors(hdr.anchors, kSampMaxAnchors);
        hdr.nSegs = collect_segments(hdr.segs, kSampMaxSegs, &hdr.textBase, &hdr.textSize);

        int slot_uid[kSampMaxSlots] = {};
        uint32_t hold_us[kSampMaxSlots] = {};
        uint32_t hold_stops[kSampMaxSlots] = {};
        uint32_t hold_max_us[kSampMaxSlots] = {};
        uint32_t hold_fails[kSampMaxSlots] = {};

        auto resolve_targets = [&]() {
            const int n = g_thread_count.load(std::memory_order_acquire);
            const int lim = n < kMaxThreads ? n : kMaxThreads;
            const int self_t = sceKernelGetThreadId();
            for (int i = 0; i < lim; ++i) {
                const int tid = g_threads[i].tid.load(std::memory_order_acquire);
                if (tid <= 0 || tid == self_t || g_threads[i].exited.load(std::memory_order_acquire)) continue;
                if (is_diag_internal_name(g_threads[i].name)) continue;
                if (!filter.matches(g_threads[i].name)) continue;
                int found = -1, free_s = -1;
                for (int s = 0; s < kSampMaxSlots; ++s) {
                    if (hdr.slots[s].used && static_cast<int>(hdr.slots[s].uid) == tid) {
                        found = s;
                        break;
                    }
                    if (!hdr.slots[s].used && free_s < 0) free_s = s;
                }
                if (found < 0 && free_s >= 0) {
                    hdr.slots[free_s].used = 1;
                    hdr.slots[free_s].uid = static_cast<uint32_t>(tid);
                    safe_copy(hdr.slots[free_s].name, sizeof(hdr.slots[free_s].name), g_threads[i].name);
                    slot_uid[free_s] = tid;
                }
            }
        };

        discover_existing_threads();
        resolve_targets();

        const uint64_t t0 = sceKernelGetProcessTimeWide();
        const uint64_t max_us = static_cast<uint64_t>(window_sec) * 1000000ull;
        uint64_t next = t0, last_resolve = t0, last_dump = t0;
        uint32_t run_samples = 0, wait_samples = 0, consecutive_fails = 0, dump_idx = 0;

        auto flush_bin = [&](bool final_dump) {
            const uint64_t now = sceKernelGetProcessTimeWide();
            BinHeader h = hdr;
            h.index = ++dump_idx;
            h.intervalMs = static_cast<uint32_t>((now - t0) / 1000ull);
            h.windowMs = h.intervalMs;
            h.runSamples = run_samples;
            h.waitSamples = wait_samples;
            uint32_t failed = 0;
            for (int s = 0; s < kSampMaxSlots; ++s) {
                h.slots[s].stops = hold_stops[s];
                h.slots[s].holdUs = hold_us[s];
                h.slots[s].holdMaxUs = hold_max_us[s];
                h.slots[s].fails = hold_fails[s];
                failed += hold_fails[s];
            }
            h.failed = failed;
            const bool wrote = write_sampler_bin(out_path, h, hist);
            plat::logf("sampler: dump #%u%s -> %s (%u ms, run=%u wait=%u distinct=%u drop=%u fail=%u)",
                       static_cast<unsigned>(h.index), final_dump ? " (final)" : "",
                       wrote ? out_path : "WRITE FAILED",
                       static_cast<unsigned>(h.windowMs),
                       static_cast<unsigned>(run_samples), static_cast<unsigned>(wait_samples),
                       static_cast<unsigned>(hist.used), static_cast<unsigned>(hist.dropped),
                       static_cast<unsigned>(failed));
        };

        while (!g_stop_req.load(std::memory_order_acquire)) {
            uint64_t now = sceKernelGetProcessTimeWide();
            if (now - t0 >= max_us) break;
            if (now - last_resolve >= 500000ull) {
                poll_running_threads();
                resolve_targets();
                last_resolve = now;
            }
            for (int s = 0; s < kSampMaxSlots; ++s) {
                if (!hdr.slots[s].used) continue;
                const int uid = slot_uid[s];
                SceKernelThreadInfo ti{};
                ti.size = sizeof(ti);
                if (sceKernelGetThreadInfo(uid, &ti) < 0) {
                    ++hold_fails[s];
                    continue;
                }
                if (ti.status & (SCE_THREAD_DORMANT | SCE_THREAD_DEAD | SCE_THREAD_DELETED | SCE_THREAD_STANDBY)) continue;
                if (!(ti.status & (SCE_THREAD_RUNNING | SCE_THREAD_READY))) {
                    const uint32_t tag = (static_cast<uint32_t>(s) & 0xFFu) | (1u << 8) | ((ti.waitType & 0xFFFFu) << 16);
                    hist.add(static_cast<uint32_t>(ti.waitId), 0u, tag);
                    ++wait_samples;
                    continue;
                }
                const uint64_t st0 = sceKernelGetProcessTimeWide();
                if (sceKernelSuspendThreadForVM(uid) < 0) {
                    ++hold_fails[s];
                    ++consecutive_fails;
                    continue;
                }
                cpu_buf[0] = cpu_bytes;
                if (vfp_bytes) vfp_buf[0] = vfp_bytes;
                const int cr = sceKernelGetThreadContextForVM(uid, cpu_buf, vfp_bytes ? vfp_buf : nullptr);
                int rr = sceKernelResumeThreadForVM(uid);
                for (int tries = 0; rr < 0 && tries < 5; ++tries) rr = sceKernelResumeThreadForVM(uid);
                const uint32_t hold = static_cast<uint32_t>(sceKernelGetProcessTimeWide() - st0);
                hold_us[s] += hold;
                ++hold_stops[s];
                if (hold > hold_max_us[s]) hold_max_us[s] = hold;
                if (cr < 0) {
                    ++hold_fails[s];
                    ++consecutive_fails;
                    continue;
                }
                consecutive_fails = 0;
                const uint32_t pc = cpu_buf[pc_word];
                const uint32_t lr = lr_word >= 0 ? cpu_buf[lr_word] : 0u;
                hist.add(pc, lr, static_cast<uint32_t>(s) & 0xFFu);
                ++run_samples;
            }
            if (dump_secs && sceKernelGetProcessTimeWide() - last_dump >= static_cast<uint64_t>(dump_secs) * 1000000ull) {
                flush_bin(false);
                last_dump = sceKernelGetProcessTimeWide();
                next = last_dump;
            }
            if (consecutive_fails >= 200u) break;
            next += period_us;
            now = sceKernelGetProcessTimeWide();
            uint64_t wait_d = next > now ? (next - now) : 0ull;
            if (wait_d > period_us) wait_d = period_us;
            if (next + 20ull * period_us < now) next = now;
            sceKernelDelayThread(static_cast<SceUInt>(wait_d < 50ull ? 50ull : wait_d));
        }

        if (dump_secs) flush_bin(true);
    }

    std::free(storage);
    g_sampler_done.store(true, std::memory_order_release);
    return 0;
}

// --------------------------------------------------------------------------- zero-malloc stack-only crash backtrace
void append_str(char* buf, size_t cap, size_t& pos, const char* s) {
    if (!s) s = "(null)";
    while (*s && pos + 1 < cap) buf[pos++] = *s++;
}

void append_hex32(char* buf, size_t cap, size_t& pos, uint32_t v) {
    static const char kHex[] = "0123456789abcdef";
    for (int sh = 28; sh >= 0 && pos + 1 < cap; sh -= 4) {
        buf[pos++] = kHex[(v >> sh) & 0xFu];
    }
}

void append_uint(char* buf, size_t cap, size_t& pos, uint32_t v) {
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v && n < 12);
    while (n > 0 && pos + 1 < cap) buf[pos++] = tmp[--n];
}

void find_own_text_bounds(uint32_t* out_lo, uint32_t* out_hi) {
    const uint32_t self_pc = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&infected_dump_crash_backtrace)) & ~1u;
    SceUID ids[64];
    SceSize n = 64;
    if (sceKernelGetModuleList(0xFF, ids, &n) >= 0) {
        for (SceSize i = 0; i < n; ++i) {
            SceKernelModuleInfo mi{};
            mi.size = sizeof(mi);
            if (sceKernelGetModuleInfo(ids[i], &mi) < 0) continue;
            for (int s = 0; s < 4; ++s) {
                const uint32_t base = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mi.segments[s].vaddr));
                const uint32_t sz = mi.segments[s].memsz;
                if (sz && self_pc >= base && self_pc < base + sz) {
                    *out_lo = base;
                    *out_hi = base + sz;
                    return;
                }
            }
        }
    }
    *out_lo = 0x81000000u;
    *out_hi = 0x84500000u;
}

int compute_safe_stack_words(const uint32_t* sp, int max_words, SceKernelThreadInfo* ti_out) {
    if (max_words <= 0) return 0;
    ti_out->size = sizeof(*ti_out);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), ti_out) >= 0 &&
        ti_out->stack != nullptr && ti_out->stackSize >= static_cast<SceInt32>(sizeof(uint32_t))) {
        const uintptr_t sp_u = reinterpret_cast<uintptr_t>(sp);
        const uintptr_t lo = reinterpret_cast<uintptr_t>(ti_out->stack);
        const uintptr_t hi = lo + static_cast<uintptr_t>(ti_out->stackSize);
        if (hi > lo && sp_u >= lo && sp_u < hi) {
            const uintptr_t avail = (hi - sp_u) / sizeof(uint32_t);
            return avail < static_cast<uintptr_t>(max_words) ? static_cast<int>(avail) : max_words;
        }
    }
    const uintptr_t sp_u = reinterpret_cast<uintptr_t>(sp);
    const int page_words = static_cast<int>((4096u - (sp_u & 4095u)) / sizeof(uint32_t));
    return max_words < page_words ? max_words : page_words;
}

}  // namespace

extern "C" void infected_diag_init(void) {
    if (g_init_done.exchange(true, std::memory_order_acq_rel)) return;
    g_stop_req.store(false, std::memory_order_release);

    const bool want_tstat = env_bool("INFECTED_TSTAT", false);
    const bool want_sampler = env_bool("INFECTED_SAMPLER", false);
    if (!want_tstat && !want_sampler) return;

    g_event_handler_uid = sceKernelRegisterThreadEventHandler(
        "infected_tstat_ev", 0x10027,
        SCE_KERNEL_THREAD_EVENT_TYPE_START | SCE_KERNEL_THREAD_EVENT_TYPE_EXIT,
        thread_event_handler, nullptr);
    discover_existing_threads();

    const int mask = diag_helper_mask();
    if (want_tstat) {
        g_tstat_thread = sceKernelCreateThread("infected_tstat", tstat_thread_main, kTstatPrio, 16 * 1024, 0, mask, nullptr);
        if (g_tstat_thread < 0 && mask != SCE_KERNEL_CPU_MASK_USER_2) {
            g_tstat_thread = sceKernelCreateThread("infected_tstat", tstat_thread_main, kTstatPrio, 16 * 1024, 0,
                                                   SCE_KERNEL_CPU_MASK_USER_2, nullptr);
        }
        if (g_tstat_thread >= 0 && sceKernelStartThread(g_tstat_thread, 0, nullptr) >= 0) {
            plat::logf("diag: tstat enabled (prio 190 / 0x%x, mask 0x%x, event_uid=0x%x)",
                       static_cast<unsigned>(kTstatPrio), static_cast<unsigned>(mask),
                       static_cast<unsigned>(g_event_handler_uid));
        } else {
            plat::logf("diag: tstat thread start failed");
            if (g_tstat_thread >= 0) {
                sceKernelDeleteThread(g_tstat_thread);
                g_tstat_thread = -1;
            }
        }
    }

    if (want_sampler) {
        g_sampler_done.store(false, std::memory_order_release);
        const int sprio = static_cast<int>(env_long("INFECTED_SAMPLER_PRIO", 64));
        g_sampler_thread = sceKernelCreateThread("infected_samp", sampler_thread_main, sprio, 64 * 1024, 0, mask, nullptr);
        if (g_sampler_thread < 0 && mask != SCE_KERNEL_CPU_MASK_USER_2) {
            g_sampler_thread = sceKernelCreateThread("infected_samp", sampler_thread_main, sprio, 64 * 1024, 0,
                                                     SCE_KERNEL_CPU_MASK_USER_2, nullptr);
        }
        if (g_sampler_thread < 0 || sceKernelStartThread(g_sampler_thread, 0, nullptr) < 0) {
            plat::logf("diag: sampler thread start failed");
            if (g_sampler_thread >= 0) {
                sceKernelDeleteThread(g_sampler_thread);
                g_sampler_thread = -1;
            }
        }
    }
}

extern "C" void infected_diag_shutdown(void) {
    if (!g_init_done.load(std::memory_order_acquire)) return;
    g_stop_req.store(true, std::memory_order_release);
    if (g_sampler_thread >= 0) {
        SceUInt tmo = 2000000;
        sceKernelWaitThreadEnd(g_sampler_thread, nullptr, &tmo);
        sceKernelDeleteThread(g_sampler_thread);
        g_sampler_thread = -1;
    }
    if (g_tstat_thread >= 0) {
        SceUInt tmo = 500000;
        sceKernelWaitThreadEnd(g_tstat_thread, nullptr, &tmo);
        sceKernelDeleteThread(g_tstat_thread);
        g_tstat_thread = -1;
    }
    if (g_event_handler_uid >= 0) {
        sceKernelUnregisterThreadEventHandler(g_event_handler_uid);
        g_event_handler_uid = -1;
    }
    g_init_done.store(false, std::memory_order_release);
}

extern "C" void infected_diag_note_thread(int tid, const char* name) {
    if (!g_init_done.load(std::memory_order_relaxed)) return;
    register_thread_tid(tid, name);
}

extern "C" void infected_dump_crash_backtrace(const char* why) {
    uint32_t text_lo = 0, text_hi = 0;
    find_own_text_bounds(&text_lo, &text_hi);

    volatile uint32_t here = 0;
    const uint32_t* sp = const_cast<const uint32_t*>(&here);
    SceKernelThreadInfo ti{};
    const int safe_words = compute_safe_stack_words(sp, 4096, &ti);

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/infected", 0777);
    const SceUID fd = sceIoOpen("ux0:data/infected/crash.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);

    char hdr[256];
    size_t pos = 0;
    append_str(hdr, sizeof(hdr), pos, "== crash: ");
    append_str(hdr, sizeof(hdr), pos, why ? why : "(null)");
    append_str(hdr, sizeof(hdr), pos, " | tid=0x");
    append_hex32(hdr, sizeof(hdr), pos, static_cast<uint32_t>(sceKernelGetThreadId()));
    append_str(hdr, sizeof(hdr), pos, " (");
    ti.name[sizeof(ti.name) - 1] = '\0';
    append_str(hdr, sizeof(hdr), pos, ti.name[0] ? ti.name : "?");
    append_str(hdr, sizeof(hdr), pos, ") text=[0x");
    append_hex32(hdr, sizeof(hdr), pos, text_lo);
    append_str(hdr, sizeof(hdr), pos, ", 0x");
    append_hex32(hdr, sizeof(hdr), pos, text_hi);
    append_str(hdr, sizeof(hdr), pos, ")\n");
    hdr[pos] = '\0';

    sceClibPrintf("%s", hdr);
    if (fd >= 0) sceIoWrite(fd, hdr, static_cast<SceSize>(pos));

    int frame = 0;
    for (int i = 0; i < safe_words && frame < 64; ++i) {
        const uint32_t w = sp[i];
        if ((w & 1u) && w >= text_lo && w < text_hi) {
            char line[64];
            size_t lp = 0;
            append_str(line, sizeof(line), lp, "  #");
            append_uint(line, sizeof(line), lp, static_cast<uint32_t>(frame));
            append_str(line, sizeof(line), lp, " 0x");
            append_hex32(line, sizeof(line), lp, w);
            append_str(line, sizeof(line), lp, " (+0x");
            append_hex32(line, sizeof(line), lp, w - text_lo);
            append_str(line, sizeof(line), lp, ")\n");
            line[lp] = '\0';
            sceClibPrintf("%s", line);
            if (fd >= 0) sceIoWrite(fd, line, static_cast<SceSize>(lp));
            ++frame;
        }
    }

    if (fd >= 0) {
        sceIoSyncByFd(fd, 0);
        sceIoClose(fd);
    }
}

#else  // !__vita__

extern "C" void infected_diag_init(void) {}
extern "C" void infected_diag_shutdown(void) {}
extern "C" void infected_diag_note_thread(int, const char*) {}
extern "C" void infected_dump_crash_backtrace(const char*) {}

#endif  // __vita__
