// vita_neon_memops.cpp: ARMv7 Cortex-A9 NEON wrappers for memcpy/memmove/memset.
//
// Replacing memcpy/memmove/memset with branchless overlapping NEON 1..128 B fast paths (zero callee-saved pushes),
// out-of-line big paths with A32 :256 aligned streaming NEON stores (avoiding Cortex-A9 write-allocate RFOs), and a
// 2-level uncached/GPU partition guard (1-MiB bitmap + 64-entry seqlock range table) speeds up vertex/state/texture/CRT
// copies across Core 0, Core 1, and Core 2.
//
// Per ARM RTABI §5.3.4, __aeabi_memcpy{,4,8}, __aeabi_memmove{,4,8}, __aeabi_memset{,4,8}, and __aeabi_memclr{,4,8}
// MUST preserve all VFP/NEON registers (q0..q15). On Vita, all 12 __wrap___aeabi_* symbols live in pure-integer Thumb-2
// assembly (vita_aeabi_memops.S) so ZERO __aeabi_* paths ever touch caller VFP/NEON registers.
#if defined(__vita__) || defined(INFECTED_NEON_MEMOPS_HOST_TEST)

#include <arm_neon.h>
#include <cstddef>
#include <cstdint>

#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
#include <atomic>
#include <psp2/kernel/sysmem.h>
#endif

#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
extern "C" {
void* __real_memcpy(void* dst, const void* src, size_t n);
void* __real_memmove(void* dst, const void* src, size_t n);
void* __real_memset(void* dst, int c, size_t n);
SceUID __real_sceKernelAllocMemBlock(const char* name, SceKernelMemBlockType type, SceSize size,
                                     SceKernelAllocMemBlockOpt* opt);
int __real_sceKernelFreeMemBlock(SceUID uid);

// Exported 512-byte 1-MiB uncached bitmap shared with vita_aeabi_memops.S.
// Words 48..63 cover [0x60000000, 0x80000000) (CDRAM / CDialogNC / Uncache) from instruction 0.
alignas(64) uint32_t g_infected_uncached_mb[128] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};
}
#endif

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize("no-tree-loop-distribute-patterns")
#endif

#if defined(__clang__)
#define INF_MEMOPS_NO_BUILTIN __attribute__((no_builtin))
#elif defined(__GNUC__)
#define INF_MEMOPS_NO_BUILTIN __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define INF_MEMOPS_NO_BUILTIN
#endif

namespace {

#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
// 2-level uncached memory guard:
//   * Level 1 (fast path): 512-byte 1-MiB bitmap (g_infected_uncached_mb[128]) pre-seeded with
//     [0x60000000, 0x80000000) and updated by __wrap_sceKernelAllocMemBlock / __wrap_sceKernelFreeMemBlock
//     for USER_RW_UNCACHE, PHYCONT_NC_RW, DEVICE_RW, etc.
//   * Level 2 (slow path on bitmap hit or >1 MiB span): lock-free seqlock check against exact [base, end)
//     entries so cached pages sharing a 1-MiB region with an uncached block never false-positive.
constexpr unsigned kMaxUncachedBlocks = 64u;

struct UncachedBlock {
    SceUID uid;
    uintptr_t base;
    uintptr_t end;  // exclusive
};

std::atomic<int> g_uncached_lock{0};
std::atomic<uint32_t> g_uncached_seq{0};
std::atomic<uint32_t> g_uncached_count{0};
std::atomic<uint32_t> g_uncached_overflow{0};
UncachedBlock g_uncached_blocks[kMaxUncachedBlocks]{};

inline bool is_cached_memblock_type(SceKernelMemBlockType type) noexcept {
    // Cacheable user memblocks encode 0xD0 in bits [15:8] (USER_RW, USER_MAIN_PHYCONT_RW, USER_MAIN_GAME_RW).
    // CDRAM, USER_RW_UNCACHE, PHYCONT_NC_RW, and DEVICE_RW do not.
    return ((static_cast<uint32_t>(type) >> 8) & 0xFFu) == 0xD0u;
}

void uncached_lock() noexcept {
    while (g_uncached_lock.exchange(1, std::memory_order_acquire) != 0) {
    }
}

void uncached_unlock() noexcept {
    g_uncached_lock.store(0, std::memory_order_release);
}

void rebuild_uncached_bitmap_locked() noexcept {
    uint32_t bits[128];
    for (unsigned i = 0; i < 128u; ++i) {
        bits[i] = (i >= 48u && i < 64u) ? 0xFFFFFFFFu : 0u;
    }
    const uint32_t count = g_uncached_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < count; ++i) {
        const uintptr_t base = g_uncached_blocks[i].base;
        const uintptr_t end = g_uncached_blocks[i].end;
        if (end <= base) continue;
        const uint32_t lo_mb = static_cast<uint32_t>(base >> 20);
        const uint32_t hi_mb = static_cast<uint32_t>((end - 1u) >> 20);
        for (uint32_t mb = lo_mb; mb <= hi_mb && mb < 4096u; ++mb) {
            bits[mb >> 5] |= (1u << (mb & 31u));
        }
    }
    if (g_uncached_overflow.load(std::memory_order_relaxed) != 0u) {
        for (unsigned i = 0; i < 128u; ++i) bits[i] = 0xFFFFFFFFu;
    }
    for (unsigned i = 0; i < 128u; ++i) {
        __atomic_store_n(&g_infected_uncached_mb[i], bits[i], __ATOMIC_RELEASE);
    }
}

void track_uncached_block(SceUID uid, void* base_ptr, size_t size) noexcept {
    if (uid < 0 || !base_ptr || size == 0u) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(base_ptr);
    const uintptr_t end = base + size;
    if (end <= base) return;
    uncached_lock();
    g_uncached_seq.fetch_add(1u, std::memory_order_acq_rel);
    const uint32_t count = g_uncached_count.load(std::memory_order_relaxed);
    bool updated = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (g_uncached_blocks[i].uid == uid) {
            g_uncached_blocks[i].base = base;
            g_uncached_blocks[i].end = end;
            updated = true;
            break;
        }
    }
    if (!updated) {
        if (count < kMaxUncachedBlocks) {
            g_uncached_blocks[count].uid = uid;
            g_uncached_blocks[count].base = base;
            g_uncached_blocks[count].end = end;
            g_uncached_count.store(count + 1u, std::memory_order_relaxed);
        } else {
            g_uncached_overflow.store(1u, std::memory_order_relaxed);
        }
    }
    rebuild_uncached_bitmap_locked();
    g_uncached_seq.fetch_add(1u, std::memory_order_release);
    uncached_unlock();
}

void untrack_uncached_block(SceUID uid) noexcept {
    if (uid < 0) return;
    if (g_uncached_count.load(std::memory_order_acquire) == 0u) return;
    uncached_lock();
    const uint32_t count = g_uncached_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < count; ++i) {
        if (g_uncached_blocks[i].uid == uid) {
            g_uncached_seq.fetch_add(1u, std::memory_order_acq_rel);
            g_uncached_blocks[i] = g_uncached_blocks[count - 1u];
            g_uncached_count.store(count - 1u, std::memory_order_relaxed);
            rebuild_uncached_bitmap_locked();
            g_uncached_seq.fetch_add(1u, std::memory_order_release);
            break;
        }
    }
    uncached_unlock();
}

inline __attribute__((always_inline)) bool maybe_uncached_mb(uintptr_t a) noexcept {
    const uint32_t mb = static_cast<uint32_t>(a >> 20);
    return ((__atomic_load_n(&g_infected_uncached_mb[mb >> 5], __ATOMIC_RELAXED) >> (mb & 31u)) & 1u) != 0u;
}

__attribute__((noinline)) bool is_uncached_range_slow(uintptr_t a, uintptr_t last) noexcept {
    if (last < a) return true;  // wraparound: conservative
    if (a < static_cast<uintptr_t>(0x80000000u) && last >= static_cast<uintptr_t>(0x60000000u)) {
        return true;
    }
    if (g_uncached_overflow.load(std::memory_order_acquire) != 0u) {
        return true;
    }
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        const uint32_t seq0 = g_uncached_seq.load(std::memory_order_acquire);
        if (seq0 & 1u) continue;
        const uint32_t count = g_uncached_count.load(std::memory_order_relaxed);
        bool hit = false;
        for (uint32_t i = 0; i < count && i < kMaxUncachedBlocks; ++i) {
            const uintptr_t base = g_uncached_blocks[i].base;
            const uintptr_t end = g_uncached_blocks[i].end;
            if (a < end && last >= base) {
                hit = true;
                break;
            }
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_uncached_seq.load(std::memory_order_relaxed) == seq0) {
            return hit;
        }
    }
    return true;
}

inline __attribute__((always_inline)) bool is_uncached_vita_range(const void* p, size_t n) noexcept {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    const uintptr_t last = a + (n ? (n - 1u) : 0u);
    if (__builtin_expect(last >= a && !maybe_uncached_mb(a) && ((a ^ last) < static_cast<uintptr_t>(1u << 20)), 1)) {
        return false;
    }
    return is_uncached_range_slow(a, last);
}

inline __attribute__((always_inline)) bool is_uncached_vita_addr(const void* p) noexcept {
    return is_uncached_vita_range(p, 1u);
}
#endif

typedef uint16_t u16_ua __attribute__((aligned(1), may_alias));
typedef uint32_t u32_ua __attribute__((aligned(1), may_alias));

inline __attribute__((always_inline)) uint16_t load_u16(const uint8_t* p) noexcept {
    return *reinterpret_cast<const u16_ua*>(p);
}
inline __attribute__((always_inline)) void store_u16(uint8_t* p, uint16_t v) noexcept {
    *reinterpret_cast<u16_ua*>(p) = v;
}
inline __attribute__((always_inline)) uint32_t load_u32(const uint8_t* p) noexcept {
    return *reinterpret_cast<const u32_ua*>(p);
}
inline __attribute__((always_inline)) void store_u32(uint8_t* p, uint32_t v) noexcept {
    *reinterpret_cast<u32_ua*>(p) = v;
}

inline __attribute__((always_inline)) void copy64_unaligned(uint8_t* d, const uint8_t* s) noexcept {
    const uint8x16_t q0 = vld1q_u8(s);
    const uint8x16_t q1 = vld1q_u8(s + 16);
    const uint8x16_t q2 = vld1q_u8(s + 32);
    const uint8x16_t q3 = vld1q_u8(s + 48);
    vst1q_u8(d, q0);
    vst1q_u8(d + 16, q1);
    vst1q_u8(d + 32, q2);
    vst1q_u8(d + 48, q3);
}

inline __attribute__((always_inline)) void fill64_unaligned(uint8_t* d, uint8x16_t v) noexcept {
    vst1q_u8(d, v);
    vst1q_u8(d + 16, v);
    vst1q_u8(d + 32, v);
    vst1q_u8(d + 48, v);
}

#if !defined(__arm__) || defined(__aarch64__)
inline __attribute__((always_inline)) void copy64_dst_aligned(uint8_t* d, const uint8_t* s) noexcept {
    const uint8x16x2_t a = vld1q_u8_x2(s);
    const uint8x16x2_t b = vld1q_u8_x2(s + 32);
    d = static_cast<uint8_t*>(__builtin_assume_aligned(d, 16));
    vst1q_u8_x2(d, a);
    vst1q_u8_x2(d + 32, b);
}
#endif

inline __attribute__((always_inline)) void fill64_dst_aligned(uint8_t* d, uint8x16_t v) noexcept {
    d = static_cast<uint8_t*>(__builtin_assume_aligned(d, 16));
    uint8x16x2_t vv;
    vv.val[0] = v;
    vv.val[1] = v;
    vst1q_u8_x2(d, vv);
    vst1q_u8_x2(d + 32, vv);
}

}  // namespace

// Large-copy path kept out of line so the <=128 B fast paths need no callee-saved register pushes.
static __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* memcpy_big(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);

    if (n < 160u) {
        // 129..159: first 64 B + middle 32 B + last 64 B (overlapping), all loaded before any store, no loop.
        const uint8x16_t a0 = vld1q_u8(s);
        const uint8x16_t a1 = vld1q_u8(s + 16);
        const uint8x16_t a2 = vld1q_u8(s + 32);
        const uint8x16_t a3 = vld1q_u8(s + 48);
        const uint8x16_t m0 = vld1q_u8(s + 64);
        const uint8x16_t m1 = vld1q_u8(s + 80);
        const uint8x16_t b0 = vld1q_u8(s + n - 64u);
        const uint8x16_t b1 = vld1q_u8(s + n - 48u);
        const uint8x16_t b2 = vld1q_u8(s + n - 32u);
        const uint8x16_t b3 = vld1q_u8(s + n - 16u);
        vst1q_u8(d, a0);
        vst1q_u8(d + 16, a1);
        vst1q_u8(d + 32, a2);
        vst1q_u8(d + 48, a3);
        vst1q_u8(d + 64, m0);
        vst1q_u8(d + 80, m1);
        vst1q_u8(d + n - 64u, b0);
        vst1q_u8(d + n - 48u, b1);
        vst1q_u8(d + n - 32u, b2);
        vst1q_u8(d + n - 16u, b3);
        return dst;
    }

    // >= 160 B: load first 32 B and last 64 B up front, align dst to 32 B (L1 cache line),
    // stream 64 B/iter with :256-aligned 32 B stores (preventing Cortex-A9 write-allocate RFOs),
    // then store the saved head & tail (always, branch-free; overlaps the aligned body).
    const uint8x16_t h0 = vld1q_u8(s);
    const uint8x16_t h1 = vld1q_u8(s + 16);
    const uint8x16_t t0 = vld1q_u8(s + n - 64u);
    const uint8x16_t t1 = vld1q_u8(s + n - 48u);
    const uint8x16_t t2 = vld1q_u8(s + n - 32u);
    const uint8x16_t t3 = vld1q_u8(s + n - 16u);
    uint8_t* const dtail = d + n - 64u;
    uint8_t* const dhead = d;
    const size_t adv = (0u - reinterpret_cast<uintptr_t>(d)) & 31u;
    d += adv;
    s += adv;
    size_t rem = n - adv;  // >= 129
#if defined(__arm__) && !defined(__aarch64__)
    if (rem >= 320u) {
        uint32_t k_pf = static_cast<uint32_t>((rem - 256u) >> 6);
        rem -= static_cast<size_t>(k_pf) << 6;
        __asm__ volatile(
            "1:\n\t"
            "pld [%[s], #256]\n\t"
            "pld [%[s], #288]\n\t"
            "vld1.8 {d16, d17, d18, d19}, [%[s]]!\n\t"
            "vld1.8 {d20, d21, d22, d23}, [%[s]]!\n\t"
            "vst1.64 {d16, d17, d18, d19}, [%[d] :256]!\n\t"
            "vst1.64 {d20, d21, d22, d23}, [%[d] :256]!\n\t"
            "subs %[k], %[k], #1\n\t"
            "bne 1b\n\t"
            : [s] "+r"(s), [d] "+r"(d), [k] "+r"(k_pf)
            :
            : "q8", "q9", "q10", "q11", "cc", "memory");
    }
    uint32_t k64 = static_cast<uint32_t>(rem >> 6);
    __asm__ volatile(
        "1:\n\t"
        "vld1.8 {d16, d17, d18, d19}, [%[s]]!\n\t"
        "vld1.8 {d20, d21, d22, d23}, [%[s]]!\n\t"
        "vst1.64 {d16, d17, d18, d19}, [%[d] :256]!\n\t"
        "vst1.64 {d20, d21, d22, d23}, [%[d] :256]!\n\t"
        "subs %[k], %[k], #1\n\t"
        "bne 1b\n\t"
        : [s] "+r"(s), [d] "+r"(d), [k] "+r"(k64)
        :
        : "q8", "q9", "q10", "q11", "cc", "memory");
#else
    d = static_cast<uint8_t*>(__builtin_assume_aligned(d, 32));
    if (rem >= 320u) {
#pragma GCC unroll 1
        do {
            __builtin_prefetch(s + 256, 0, 0);
            __builtin_prefetch(s + 288, 0, 0);
            copy64_dst_aligned(d, s);
            s += 64u;
            d += 64u;
            rem -= 64u;
        } while (rem >= 320u);
    }
#pragma GCC unroll 1
    do {
        copy64_dst_aligned(d, s);
        s += 64u;
        d += 64u;
        rem -= 64u;
    } while (rem >= 64u);
#endif
    vst1q_u8(dhead, h0);
    vst1q_u8(dhead + 16, h1);
    vst1q_u8(dtail, t0);
    vst1q_u8(dtail + 16, t1);
    vst1q_u8(dtail + 32, t2);
    vst1q_u8(dtail + 48, t3);
    return dst;
}

#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
extern "C" SceUID __wrap_sceKernelAllocMemBlock(const char* name, SceKernelMemBlockType type, SceSize size,
                                                SceKernelAllocMemBlockOpt* opt) {
    const SceUID uid = __real_sceKernelAllocMemBlock(name, type, size, opt);
    if (uid >= 0 && !is_cached_memblock_type(type)) {
        void* base = nullptr;
        if (sceKernelGetMemBlockBase(uid, &base) >= 0 && base != nullptr) {
            track_uncached_block(uid, base, static_cast<size_t>(size));
        }
    }
    return uid;
}

extern "C" int __wrap_sceKernelFreeMemBlock(SceUID uid) {
    const int rc = __real_sceKernelFreeMemBlock(uid);
    if (rc >= 0) {
        untrack_uncached_block(uid);
    }
    return rc;
}
#endif

extern "C" __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* __wrap_memcpy(
    void* dst, const void* src, size_t n) {
    if (__builtin_expect(n == 0u, 0)) return dst;
#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
    if (__builtin_expect(is_uncached_vita_range(dst, n) || is_uncached_vita_range(src, n), 0)) {
        return __real_memcpy(dst, src, n);
    }
#endif
    // No __restrict: keeps loads-before-stores ordering deterministic so small/medium overlapping copies stay memmove-safe.
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);

    if (n > 128u) return memcpy_big(dst, src, n);

    if (n < 16u) {
        if (n >= 8u) {
            const uint8x8_t a = vld1_u8(s);
            const uint8x8_t b = vld1_u8(s + n - 8u);
            vst1_u8(d, a);
            vst1_u8(d + n - 8u, b);
        } else if (n >= 4u) {
            const uint32_t a = load_u32(s);
            const uint32_t b = load_u32(s + n - 4u);
            store_u32(d, a);
            store_u32(d + n - 4u, b);
        } else if (n >= 2u) {
            const uint16_t a = load_u16(s);
            const uint16_t b = load_u16(s + n - 2u);
            store_u16(d, a);
            store_u16(d + n - 2u, b);
        } else {
            d[0] = s[0];
        }
        return dst;
    }

    if (n <= 32u) {
        const uint8x16_t q0 = vld1q_u8(s);
        const uint8x16_t q1 = vld1q_u8(s + n - 16u);
        vst1q_u8(d, q0);
        vst1q_u8(d + n - 16u, q1);
        return dst;
    }

    if (n <= 48u) {
        const uint8x16_t q0 = vld1q_u8(s);
        const uint8x16_t q1 = vld1q_u8(s + 16u);
        const uint8x16_t q2 = vld1q_u8(s + n - 16u);
        vst1q_u8(d, q0);
        vst1q_u8(d + 16u, q1);
        vst1q_u8(d + n - 16u, q2);
        return dst;
    }

    if (n <= 64u) {
        const uint8x16_t q0 = vld1q_u8(s);
        const uint8x16_t q1 = vld1q_u8(s + 16u);
        const uint8x16_t q2 = vld1q_u8(s + n - 32u);
        const uint8x16_t q3 = vld1q_u8(s + n - 16u);
        vst1q_u8(d, q0);
        vst1q_u8(d + 16u, q1);
        vst1q_u8(d + n - 32u, q2);
        vst1q_u8(d + n - 16u, q3);
        return dst;
    }

    // 65..128: first 64 B + last 64 B (overlapping), all loaded before any store, no callee-saved pushes.
#if defined(__arm__) && !defined(__aarch64__)
    const uint8_t* sp = s;
    const uint8_t* sp_tail = s + n - 64u;
    uint8_t* dp = d;
    uint8_t* dp_tail = d + n - 64u;
    __asm__ volatile(
        "vld1.8 {d16, d17, d18, d19}, [%[sp]]!\n\t"
        "vld1.8 {d20, d21, d22, d23}, [%[sp]]\n\t"
        "vld1.8 {d24, d25, d26, d27}, [%[spt]]!\n\t"
        "vld1.8 {d28, d29, d30, d31}, [%[spt]]\n\t"
        "vst1.8 {d16, d17, d18, d19}, [%[dp]]!\n\t"
        "vst1.8 {d20, d21, d22, d23}, [%[dp]]\n\t"
        "vst1.8 {d24, d25, d26, d27}, [%[dpt]]!\n\t"
        "vst1.8 {d28, d29, d30, d31}, [%[dpt]]\n\t"
        : [sp] "+r"(sp), [spt] "+r"(sp_tail), [dp] "+r"(dp), [dpt] "+r"(dp_tail)
        :
        : "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "memory");
#else
    const uint8x16_t a0 = vld1q_u8(s);
    const uint8x16_t a1 = vld1q_u8(s + 16);
    const uint8x16_t a2 = vld1q_u8(s + 32);
    const uint8x16_t a3 = vld1q_u8(s + 48);
    const uint8x16_t b0 = vld1q_u8(s + n - 64u);
    const uint8x16_t b1 = vld1q_u8(s + n - 48u);
    const uint8x16_t b2 = vld1q_u8(s + n - 32u);
    const uint8x16_t b3 = vld1q_u8(s + n - 16u);
    vst1q_u8(d, a0);
    vst1q_u8(d + 16, a1);
    vst1q_u8(d + 32, a2);
    vst1q_u8(d + 48, a3);
    vst1q_u8(d + n - 64u, b0);
    vst1q_u8(d + n - 48u, b1);
    vst1q_u8(d + n - 32u, b2);
    vst1q_u8(d + n - 16u, b3);
#endif
    return dst;
}

extern "C" __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* __wrap_memmove(
    void* dst, const void* src, size_t n) {
    if (__builtin_expect(n == 0u || dst == src, 0)) return dst;

#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
    if (__builtin_expect(is_uncached_vita_range(dst, n) || is_uncached_vita_range(src, n), 0)) {
        return __real_memmove(dst, src, n);
    }
#endif

    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    const uintptr_t du = reinterpret_cast<uintptr_t>(d);
    const uintptr_t su = reinterpret_cast<uintptr_t>(s);

    // Strictly non-overlapping: safe to delegate to __wrap_memcpy.
    // Forward overlap (du < su && su - du < n) must not call __wrap_memcpy, because its alignment head
    // and overlapping tail re-read bytes already overwritten.
    if (du < su) {
        const size_t dist = static_cast<size_t>(su - du);
        if (dist >= n) {
            return __wrap_memcpy(dst, src, n);
        }
        if (dist >= 64u) {
            while (n >= 64u) {
                copy64_unaligned(d, s);
                d += 64u;
                s += 64u;
                n -= 64u;
            }
        }
        // Single-register 16 B load-before-store is safe for any forward shift (dist >= 1).
        while (n >= 16u) {
            const uint8x16_t q = vld1q_u8(s);
            vst1q_u8(d, q);
            d += 16u;
            s += 16u;
            n -= 16u;
        }
        if (n >= 8u) {
            const uint8x8_t v = vld1_u8(s);
            vst1_u8(d, v);
            d += 8u;
            s += 8u;
            n -= 8u;
        }
        while (n > 0u) {
            *d++ = *s++;
            --n;
        }
        return dst;
    }

    const size_t dist = static_cast<size_t>(du - su);
    if (dist >= n) {
        return __wrap_memcpy(dst, src, n);
    }

    // Backward overlap (du > su && du - su < n): copy strictly from back to front.
    d += n;
    s += n;
    if (dist >= 64u) {
        while (n >= 64u) {
            n -= 64u;
            s -= 64u;
            d -= 64u;
            copy64_unaligned(d, s);
        }
    }
    while (n >= 16u) {
        n -= 16u;
        s -= 16u;
        d -= 16u;
        const uint8x16_t q = vld1q_u8(s);
        vst1q_u8(d, q);
    }
    if (n >= 8u) {
        n -= 8u;
        s -= 8u;
        d -= 8u;
        const uint8x8_t v = vld1_u8(s);
        vst1_u8(d, v);
    }
    while (n > 0u) {
        --n;
        --s;
        --d;
        *d = *s;
    }
    return dst;
}

static __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* memset_big(void* dst, uint32_t byte, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const uint8x16_t v = vdupq_n_u8(static_cast<uint8_t>(byte));

    uint8_t* const dtail = d + n - 64u;
#if defined(__arm__) && !defined(__aarch64__)
    uint8_t* const dhead = d;
    vst1q_u8(dhead, v);
    vst1q_u8(dhead + 16u, v);
    const size_t adv = (0u - reinterpret_cast<uintptr_t>(d)) & 31u;
    d += adv;
    size_t rem = n - adv;  // >= 98
    uint32_t k64 = static_cast<uint32_t>(rem >> 6);
    __asm__ volatile(
        "vdup.8 q8, %[b]\n\t"
        "vmov q9, q8\n\t"
        "1:\n\t"
        "vst1.64 {d16, d17, d18, d19}, [%[d] :256]!\n\t"
        "vst1.64 {d16, d17, d18, d19}, [%[d] :256]!\n\t"
        "subs %[k], %[k], #1\n\t"
        "bne 1b\n\t"
        : [d] "+r"(d), [k] "+r"(k64)
        : [b] "r"(byte)
        : "q8", "q9", "cc", "memory");
#else
    vst1q_u8(d, v);
    const size_t adv = (0u - reinterpret_cast<uintptr_t>(d)) & 15u;
    d += adv;
    size_t rem = n - adv;  // >= 113
    d = static_cast<uint8_t*>(__builtin_assume_aligned(d, 16));
#pragma GCC unroll 1
    do {
        fill64_dst_aligned(d, v);
        d += 64u;
        rem -= 64u;
    } while (rem >= 64u);
#endif
    fill64_unaligned(dtail, v);
    return dst;
}

extern "C" __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* __wrap_memset(void* dst, int c, size_t n) {
    if (__builtin_expect(n == 0u, 0)) return dst;
#if defined(__vita__) && !defined(INFECTED_NEON_MEMOPS_HOST_TEST)
    if (__builtin_expect(is_uncached_vita_range(dst, n), 0)) {
        return __real_memset(dst, c, n);
    }
#endif
    auto* d = static_cast<uint8_t*>(dst);
    const uint32_t byte = static_cast<uint8_t>(c);

    if (n < 16u) {
        const uint32_t v32 = byte * 0x01010101u;
        if (n >= 8u) {
            store_u32(d, v32);
            store_u32(d + 4, v32);
            store_u32(d + n - 8u, v32);
            store_u32(d + n - 4u, v32);
        } else if (n >= 4u) {
            store_u32(d, v32);
            store_u32(d + n - 4u, v32);
        } else {
            d[0] = static_cast<uint8_t>(byte);
            d[n >> 1] = static_cast<uint8_t>(byte);
            d[n - 1u] = static_cast<uint8_t>(byte);
        }
        return dst;
    }

    if (n > 128u) return memset_big(dst, byte, n);

    const uint8x16_t v = vdupq_n_u8(static_cast<uint8_t>(byte));

    if (n <= 32u) {
        vst1q_u8(d, v);
        vst1q_u8(d + n - 16u, v);
        return dst;
    }

    if (n <= 48u) {
        vst1q_u8(d, v);
        vst1q_u8(d + 16u, v);
        vst1q_u8(d + n - 16u, v);
        return dst;
    }

    if (n <= 64u) {
        vst1q_u8(d, v);
        vst1q_u8(d + 16u, v);
        vst1q_u8(d + n - 32u, v);
        vst1q_u8(d + n - 16u, v);
        return dst;
    }

    // 65..128: first 64 B + last 64 B (overlapping), no out-of-line call.
    fill64_unaligned(d, v);
    fill64_unaligned(d + n - 64u, v);
    return dst;
}

#if !defined(__vita__) || defined(INFECTED_NEON_MEMOPS_HOST_TEST)
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memcpy(void* dst, const void* src, size_t n) {
    __wrap_memcpy(dst, src, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memcpy4(void* dst, const void* src, size_t n) {
    __wrap_memcpy(dst, src, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memcpy8(void* dst, const void* src, size_t n) {
    __wrap_memcpy(dst, src, n);
}

extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memmove(void* dst, const void* src, size_t n) {
    __wrap_memmove(dst, src, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memmove4(void* dst, const void* src, size_t n) {
    __wrap_memmove(dst, src, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memmove8(void* dst, const void* src, size_t n) {
    __wrap_memmove(dst, src, n);
}

// ARM EABI argument order: __aeabi_memset(dest, n, c) takes n SECOND and c THIRD.
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memset(void* dst, size_t n, int c) {
    __wrap_memset(dst, c, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memset4(void* dst, size_t n, int c) {
    __wrap_memset(dst, c, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memset8(void* dst, size_t n, int c) {
    __wrap_memset(dst, c, n);
}

extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memclr(void* dst, size_t n) {
    __wrap_memset(dst, 0, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memclr4(void* dst, size_t n) {
    __wrap_memset(dst, 0, n);
}
extern "C" INF_MEMOPS_NO_BUILTIN void __wrap___aeabi_memclr8(void* dst, size_t n) {
    __wrap_memset(dst, 0, n);
}
#endif

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

#endif  // __vita__ || INFECTED_NEON_MEMOPS_HOST_TEST
