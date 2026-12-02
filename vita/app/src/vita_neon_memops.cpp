// vita_neon_memops.cpp: ARMv7 Cortex-A9 NEON wrappers for all 15 memcpy/memmove/memset/__aeabi_* symbols.
//
// VitaSDK's libc.a links slow soft-ARM aeabi_memmove-soft.o / aeabi_memset-soft.o. Replacing all 15 symbols with
// branchless overlapping NEON 1..64 B and 64 B/iter Cortex-A9 PLD loops speeds up vertex/state/texture/CRT copies
// across Core 0, Core 1, and Core 2.
#if defined(__vita__) || defined(INFECTED_NEON_MEMOPS_HOST_TEST)

#include <arm_neon.h>
#include <cstddef>
#include <cstdint>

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

}  // namespace

extern "C" __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* __wrap_memcpy(
    void* __restrict dst, const void* __restrict src, size_t n) {
    if (__builtin_expect(n == 0u, 0)) return dst;

    auto* __restrict d = static_cast<uint8_t*>(dst);
    const auto* __restrict s = static_cast<const uint8_t*>(src);

    if (n < 16u) {
        if (n >= 8u) {
            const uint8x8_t a = vld1_u8(s);
            const uint8x8_t b = vld1_u8(s + n - 8u);
            vst1_u8(d, a);
            vst1_u8(d + n - 8u, b);
            return dst;
        }
        if (n >= 4u) {
            const uint32_t a = load_u32(s);
            const uint32_t b = load_u32(s + n - 4u);
            store_u32(d, a);
            store_u32(d + n - 4u, b);
            return dst;
        }
        if (n >= 2u) {
            const uint16_t a = load_u16(s);
            const uint16_t b = load_u16(s + n - 2u);
            store_u16(d, a);
            store_u16(d + n - 2u, b);
            return dst;
        }
        d[0] = s[0];
        return dst;
    }

    if (n <= 32u) {
        const uint8x16_t q0 = vld1q_u8(s);
        const uint8x16_t q1 = vld1q_u8(s + n - 16u);
        vst1q_u8(d, q0);
        vst1q_u8(d + n - 16u, q1);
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

    if (n >= 256u) {
        const uint8x16_t head = vld1q_u8(s);
        vst1q_u8(d, head);
        const size_t adv = 16u - (reinterpret_cast<uintptr_t>(d) & 15u);
        d += adv;
        s += adv;
        n -= adv;
        do {
            __builtin_prefetch(s + 256, 0, 0);
            __builtin_prefetch(s + 288, 0, 0);
            copy64_unaligned(d, s);
            s += 64u;
            d += 64u;
            n -= 64u;
        } while (n >= 64u);
    } else {
        do {
            copy64_unaligned(d, s);
            s += 64u;
            d += 64u;
            n -= 64u;
        } while (n >= 64u);
    }

    if (n) {
        copy64_unaligned(d + n - 64u, s + n - 64u);
    }
    return dst;
}

extern "C" __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* __wrap_memmove(
    void* dst, const void* src, size_t n) {
    if (__builtin_expect(n == 0u || dst == src, 0)) return dst;

    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    const uintptr_t du = reinterpret_cast<uintptr_t>(d);
    const uintptr_t su = reinterpret_cast<uintptr_t>(s);

    // Strictly non-overlapping: safe to delegate to __restrict overlapping-head/tail NEON memcpy.
    // Note: forward overlap (du < su && su - du < n) MUST NOT call __wrap_memcpy, because
    // __wrap_memcpy's alignment head and overlapping 64 B tail re-read bytes already overwritten.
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
        // Single-register 16 B load-before-store is safe for any forward shift (dist >= 1):
        // d + 16 < s + 16 so bytes at s + 16.. are untouched.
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
    // Single-register 16 B load-before-store is safe for any backward shift (dist >= 1):
    // d - 16 > s - 16 so bytes below s - 16 are untouched.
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

extern "C" __attribute__((noinline)) INF_MEMOPS_NO_BUILTIN void* __wrap_memset(void* dst, int c, size_t n) {
    if (__builtin_expect(n == 0u, 0)) return dst;

    auto* d = static_cast<uint8_t*>(dst);
    const uint8_t byte = static_cast<uint8_t>(c);

    if (n < 16u) {
        if (n >= 8u) {
            const uint8x8_t v8 = vdup_n_u8(byte);
            vst1_u8(d, v8);
            vst1_u8(d + n - 8u, v8);
            return dst;
        }
        const uint32_t v32 = static_cast<uint32_t>(byte) * 0x01010101u;
        if (n >= 4u) {
            store_u32(d, v32);
            store_u32(d + n - 4u, v32);
            return dst;
        }
        if (n >= 2u) {
            const uint16_t v16 = static_cast<uint16_t>(v32);
            store_u16(d, v16);
            store_u16(d + n - 2u, v16);
            return dst;
        }
        d[0] = byte;
        return dst;
    }

    const uint8x16_t v = vdupq_n_u8(byte);

    if (n <= 32u) {
        vst1q_u8(d, v);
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

    if (n >= 256u) {
        vst1q_u8(d, v);
        const size_t adv = 16u - (reinterpret_cast<uintptr_t>(d) & 15u);
        d += adv;
        n -= adv;
    }

    do {
        fill64_unaligned(d, v);
        d += 64u;
        n -= 64u;
    } while (n >= 64u);

    if (n) {
        fill64_unaligned(d + n - 64u, v);
    }
    return dst;
}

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

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

#endif  // __vita__ || INFECTED_NEON_MEMOPS_HOST_TEST
