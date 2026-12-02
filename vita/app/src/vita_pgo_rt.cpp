// vita_pgo_rt.cpp - GCC 15 single merge-stream gcov runtime for PS Vita (INFECTED_PGO_GEN builds).
//
// VitaSDK's libgcov.a (GCC 15.2, inhibit_libc) provides __gcov_info_to_gcda, __gcov_filename_to_gcfn, and the merge
// callbacks, while the profiler entry points and __gcov_exit are stubs. Compiling with:
//   -fprofile-generate -fno-profile-values -fprofile-update=atomic -fprofile-info-section=gcov_info
// places every TU's gcov_info* in section "gcov_info", bracketed by __start_gcov_info .. __stop_gcov_info.
// This TU provides the GCC 15 profiler entry points and streams all counters to ux0:data/infected/pgo.gcda.stream
// every 30 s (configurable via INFECTED_PGO_DUMP_SECS), on trigger file ux0:data/infected/pgo_dump_now, and on clean exit.
#if defined(__vita__) && defined(INFECTED_PGO_GEN)

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef INFECTED_PGO_KVP_POOL
#define INFECTED_PGO_KVP_POOL 32768
#endif

extern "C" {

typedef int64_t gcov_type;  // __LIBGCC_GCOV_TYPE_SIZE == 64 on arm-vita-eabi
struct gcov_info;
struct gcov_kvp {
    gcov_type value;
    gcov_type count;
    gcov_kvp* next;
};
typedef void (*gcov_dump_fn)(const void*, unsigned, void*);
typedef void (*gcov_fname_fn)(const char*, void*);
typedef void* (*gcov_alloc_fn)(unsigned, void*);

void __gcov_info_to_gcda(const gcov_info*, gcov_fname_fn, gcov_dump_fn, gcov_alloc_fn, void*);
void __gcov_filename_to_gcfn(const char*, gcov_dump_fn, void*);
extern const gcov_info* const __start_gcov_info[] __attribute__((weak));
extern const gcov_info* const __stop_gcov_info[] __attribute__((weak));

static gcov_kvp g_kvp_pool[INFECTED_PGO_KVP_POOL];
static unsigned g_kvp_next = 0;

static inline gcov_kvp* alloc_kvp(void) {
    const unsigned i = __atomic_fetch_add(&g_kvp_next, 1u, __ATOMIC_RELAXED);
    if (i < INFECTED_PGO_KVP_POOL) return &g_kvp_pool[i];
    return static_cast<gcov_kvp*>(calloc(1, sizeof(gcov_kvp)));
}

static inline void cnt_add(gcov_type* c, gcov_type v, int atomic) {
    if (atomic) __atomic_fetch_add(c, v, __ATOMIC_RELAXED);
    else *c += v;
}

static inline unsigned topn_add(gcov_type* counters, gcov_type value, gcov_type count, int atomic, int inc_total) {
    if (inc_total) {
        if (counters[0] < 0) return 0;
        cnt_add(&counters[0], 1, atomic);
    }
    gcov_kvp* prev = nullptr;
    gcov_kvp* minimal = nullptr;
    gcov_kvp* cur = reinterpret_cast<gcov_kvp*>(static_cast<intptr_t>(counters[2]));
    while (cur) {
        if (cur->value == value) {
            cnt_add(&cur->count, count, atomic);
            return 0;
        }
        if (!minimal || cur->count < minimal->count) minimal = cur;
        prev = cur;
        cur = cur->next;
    }
    if (counters[1] == 32) {
        if (minimal && --minimal->count < count) {
            minimal->value = value;
            minimal->count = count;
        }
        return 1;
    }
    gcov_kvp* n = alloc_kvp();
    if (!n) return 0;
    n->value = value;
    n->count = count;
    int ok = 0;
    if (!counters[2]) {
        if (atomic) {
            gcov_kvp** p = reinterpret_cast<gcov_kvp**>(&counters[2]);
            ok = !__sync_val_compare_and_swap(p, static_cast<gcov_kvp*>(nullptr), n);
        } else {
            counters[2] = static_cast<gcov_type>(reinterpret_cast<intptr_t>(n));
            ok = 1;
        }
    } else if (prev && !prev->next) {
        if (atomic) ok = !__sync_val_compare_and_swap(&prev->next, static_cast<gcov_kvp*>(nullptr), n);
        else {
            prev->next = n;
            ok = 1;
        }
    }
    if (ok) cnt_add(&counters[1], 1, atomic);
    return 0;
}

struct indirect_call_tuple {
    void* callee;
    gcov_type* counters;
};

indirect_call_tuple __gcov_indirect_call{};
gcov_type __gcov_time_profiler_counter = 0;

void __gcov_interval_profiler(gcov_type* c, gcov_type v, int start, unsigned steps) {
    const gcov_type d = v - start;
    if (d < 0) c[steps + 1]++;
    else if (d >= static_cast<gcov_type>(steps)) c[steps]++;
    else c[d]++;
}

void __gcov_interval_profiler_atomic(gcov_type* c, gcov_type v, int start, unsigned steps) {
    const gcov_type d = v - start;
    if (d < 0) __atomic_fetch_add(&c[steps + 1], 1, __ATOMIC_RELAXED);
    else if (d >= static_cast<gcov_type>(steps)) __atomic_fetch_add(&c[steps], 1, __ATOMIC_RELAXED);
    else __atomic_fetch_add(&c[d], 1, __ATOMIC_RELAXED);
}

void __gcov_pow2_profiler(gcov_type* c, gcov_type v) {
    if (v == 0 || (v & (v - 1))) c[0]++;
    else c[1]++;
}

void __gcov_pow2_profiler_atomic(gcov_type* c, gcov_type v) {
    if (v == 0 || (v & (v - 1))) __atomic_fetch_add(&c[0], 1, __ATOMIC_RELAXED);
    else __atomic_fetch_add(&c[1], 1, __ATOMIC_RELAXED);
}

void __gcov_topn_values_profiler(gcov_type* c, gcov_type v) { topn_add(c, v, 1, 0, 1); }
void __gcov_topn_values_profiler_atomic(gcov_type* c, gcov_type v) { topn_add(c, v, 1, 1, 1); }

void __gcov_indirect_call_profiler_v4(gcov_type value, void* cur_func) {
    if (cur_func == __gcov_indirect_call.callee) topn_add(__gcov_indirect_call.counters, value, 1, 0, 1);
    __gcov_indirect_call.callee = nullptr;
}

void __gcov_indirect_call_profiler_v4_atomic(gcov_type value, void* cur_func) {
    if (cur_func == __gcov_indirect_call.callee) topn_add(__gcov_indirect_call.counters, value, 1, 1, 1);
    __gcov_indirect_call.callee = nullptr;
}

void __gcov_average_profiler(gcov_type* c, gcov_type v) {
    c[0] += v;
    c[1]++;
}

void __gcov_average_profiler_atomic(gcov_type* c, gcov_type v) {
    __atomic_fetch_add(&c[0], v, __ATOMIC_RELAXED);
    __atomic_fetch_add(&c[1], 1, __ATOMIC_RELAXED);
}

void __gcov_ior_profiler(gcov_type* c, gcov_type v) { *c |= v; }
void __gcov_ior_profiler_atomic(gcov_type* c, gcov_type v) { __atomic_fetch_or(&c[0], v, __ATOMIC_RELAXED); }

void __gcov_merge_time_profile(gcov_type*, unsigned) {}
void __gcov_exit(void) {}

}  // extern "C"

namespace {

constexpr const char kOutDir[] = "ux0:data/infected";
constexpr const char kOutPath[] = "ux0:data/infected/pgo.gcda.stream";
constexpr const char kPartPath[] = "ux0:data/infected/pgo.gcda.stream.part";
constexpr const char kBakPath[] = "ux0:data/infected/pgo.gcda.stream.bak";
constexpr const char kTriggerPath[] = "ux0:data/infected/pgo_dump_now";
constexpr const char kLogPath[] = "ux0:data/infected/pgo.log";

constexpr unsigned kBufBytes = 64u * 1024u;
alignas(16) unsigned char g_buf[kBufBytes];
unsigned g_len = 0;
SceUID g_fd = -1;
bool g_fail = false;

alignas(16) unsigned char g_arena[512u * 1024u];
unsigned g_arena_used = 0;

SceUID g_log_fd = -1;
bool g_dumping = false;
bool g_stop_req = false;
SceUID g_pgo_thread = -1;

void pgo_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void pgo_log(const char* fmt, ...) {
    if (g_log_fd < 0) {
        sceIoMkdir("ux0:data", 0777);
        sceIoMkdir(kOutDir, 0777);
        g_log_fd = sceIoOpen(kLogPath, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    }
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n > 0) {
        const unsigned len = static_cast<unsigned>(n < static_cast<int>(sizeof(b)) ? n : static_cast<int>(sizeof(b)) - 1);
        sceClibPrintf("%.*s", static_cast<int>(len), b);
        if (g_log_fd >= 0) sceIoWrite(g_log_fd, b, len);
    }
}

void flush_buf() {
    if (g_len && !g_fail) {
        if (sceIoWrite(g_fd, g_buf, g_len) != static_cast<SceSSize>(g_len)) g_fail = true;
    }
    g_len = 0;
}

void dump_cb(const void* p, unsigned n, void*) {
    const unsigned char* s = static_cast<const unsigned char*>(p);
    while (n) {
        unsigned k = kBufBytes - g_len;
        if (k > n) k = n;
        memcpy(g_buf + g_len, s, k);
        g_len += k;
        s += k;
        n -= k;
        if (g_len == kBufBytes) flush_buf();
    }
}

void fname_cb(const char* name, void* arg) {
#ifdef INFECTED_PGO_BUILD_DIR
    static const char base[] = INFECTED_PGO_BUILD_DIR;
    const size_t bl = sizeof(base) - 1;
    if (strncmp(name, base, bl) == 0 && name[bl] == '/') name += bl + 1;
#endif
    __gcov_filename_to_gcfn(name, dump_cb, arg);
}

void* alloc_cb(unsigned n, void*) {
    n = (n + 15u) & ~15u;
    if (g_arena_used + n > sizeof(g_arena)) return nullptr;
    void* r = g_arena + g_arena_used;
    g_arena_used += n;
    return r;
}

int pgo_dump_now() {
    const gcov_info* const* begin = __start_gcov_info;
    const gcov_info* const* end = __stop_gcov_info;
    if (!begin || !end || begin == end) return 0;
    if (__atomic_exchange_n(&g_dumping, true, __ATOMIC_ACQ_REL)) return -1;

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(kOutDir, 0777);
    g_fd = sceIoOpen(kPartPath, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (g_fd < 0) {
        pgo_log("pgo: cannot create %s (0x%08x)\n", kPartPath, static_cast<unsigned>(g_fd));
        __atomic_store_n(&g_dumping, false, __ATOMIC_RELEASE);
        return -2;
    }

    g_len = 0;
    g_fail = false;
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    unsigned units = 0;
    for (const gcov_info* const* it = __start_gcov_info; it && it != __stop_gcov_info; ++it, ++units) {
        if (!*it) continue;
        g_arena_used = 0;
        __gcov_info_to_gcda(*it, fname_cb, dump_cb, alloc_cb, nullptr);
    }
    flush_buf();
    sceIoSyncByFd(g_fd, 0);
    sceIoClose(g_fd);
    g_fd = -1;

    if (g_fail) {
        sceIoRemove(kPartPath);
        pgo_log("pgo: write failed\n");
        __atomic_store_n(&g_dumping, false, __ATOMIC_RELEASE);
        return -3;
    }

    sceIoRemove(kBakPath);
    sceIoRename(kOutPath, kBakPath);
    sceIoRename(kPartPath, kOutPath);
    pgo_log("pgo: dumped %u units to %s in %u ms (kvp=%u)\n",
            units, kOutPath,
            static_cast<unsigned>((sceKernelGetProcessTimeWide() - t0) / 1000ull),
            g_kvp_next);
    __atomic_store_n(&g_dumping, false, __ATOMIC_RELEASE);
    return 0;
}

unsigned pgo_interval_secs() {
    const char* e = getenv("INFECTED_PGO_DUMP_SECS");
    if (!e || !*e) return 30u;
    const long v = strtol(e, nullptr, 10);
    return v <= 0 ? 0u : static_cast<unsigned>(v);
}

int pgo_thread(SceSize, void*) {
    const unsigned secs = pgo_interval_secs();
    const unsigned units = (__start_gcov_info && __stop_gcov_info)
                               ? static_cast<unsigned>(__stop_gcov_info - __start_gcov_info)
                               : 0u;
    pgo_log("pgo: runtime up, units=%u, dump_secs=%u\n", units, secs);
    unsigned since = 0;
    while (!__atomic_load_n(&g_stop_req, __ATOMIC_ACQUIRE)) {
        sceKernelDelayThread(1000 * 1000);
        if (__atomic_load_n(&g_stop_req, __ATOMIC_ACQUIRE)) break;
        ++since;
        SceIoStat st{};
        const bool req = sceIoGetstat(kTriggerPath, &st) >= 0;
        if (req) sceIoRemove(kTriggerPath);
        if (req || (secs && since >= secs)) {
            since = 0;
            pgo_dump_now();
        }
    }
    return 0;
}

void pgo_atexit() {
    __atomic_store_n(&g_stop_req, true, __ATOMIC_RELEASE);
    if (g_pgo_thread >= 0) {
        SceUInt tmo = 2000000;
        sceKernelWaitThreadEnd(g_pgo_thread, nullptr, &tmo);
        sceKernelDeleteThread(g_pgo_thread);
        g_pgo_thread = -1;
    }
    pgo_dump_now();
}

__attribute__((constructor)) void infected_pgo_start() {
    // Pin off Core 0/1: try Core 3 (0x80000) first, else Core 2 (SCE_KERNEL_CPU_MASK_USER_2), at low priority 190.
    SceUID t = sceKernelCreateThread("infected_pgo", pgo_thread, 0x1000011E, 64 * 1024, 0, 0x80000, nullptr);
    if (t < 0) {
        t = sceKernelCreateThread("infected_pgo", pgo_thread, 0x1000011E, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    }
    if (t >= 0 && sceKernelStartThread(t, 0, nullptr) >= 0) {
        g_pgo_thread = t;
    } else if (t >= 0) {
        sceKernelDeleteThread(t);
    }
    atexit(pgo_atexit);
}

}  // namespace

extern "C" int infected_pgo_dump(void) { return pgo_dump_now(); }

extern "C" void infected_pgo_shutdown(void) { pgo_atexit(); }

#else  // !(__vita__ && INFECTED_PGO_GEN)

extern "C" int infected_pgo_dump(void) { return 0; }
extern "C" void infected_pgo_shutdown(void) {}

#endif
