// Strong Vita replacement for newlib gettimeofday(tv, tz) built on
// sceKernelGetProcessTimeLow() with lock-free 64-bit monotonic extension
// (+ FastRatio64(1, 1000000)) so callers never pay a slow RTC/libc gettimeofday
// or Wide-clock round-trip on hot wall-clock reads.
#if defined(__vita__)

#ifndef INFECTED_FAST_GETTIMEOFDAY
#define INFECTED_FAST_GETTIMEOFDAY 1
#endif

#if INFECTED_FAST_GETTIMEOFDAY

#include <psp2/kernel/processmgr.h>
#include <reent.h>
#include <sys/time.h>

#include <cstdint>
#include <ctime>

namespace {

constexpr uint64_t MulHi64(uint64_t a, uint64_t b) noexcept {
    const uint64_t al = static_cast<uint32_t>(a);
    const uint64_t ah = a >> 32;
    const uint64_t bl = static_cast<uint32_t>(b);
    const uint64_t bh = b >> 32;

    const uint64_t ll = al * bl;
    const uint64_t lh = al * bh;
    const uint64_t hl = ah * bl;
    const uint64_t hh = ah * bh;

    const uint64_t mid = (ll >> 32) + static_cast<uint32_t>(lh) + static_cast<uint32_t>(hl);
    return hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
}

struct FastRatio64 {
    uint64_t mul;
    uint32_t shift;

    static consteval FastRatio64 Make(uint64_t num, uint64_t den) noexcept {
        // Compute ceil((2^(64 + shift) * num) / den) without __int128
        // (unavailable on 32-bit ARMv7). For num=1, den=1000000, shift=19
        // keeps mul < 2^54 and exact for all delta_us < 2^63 (~292,471 years).
        uint32_t s = 0;
        uint64_t thresh = 1;
        while ((thresh << 1) <= den && s < 63) {
            thresh <<= 1;
            ++s;
        }
        uint64_t q = 0;
        uint64_t r = 0;
        const uint32_t shiftBits = 64u + s;
        const uint32_t totalBits = shiftBits + 64u;
        for (uint32_t bit = totalBits; bit > 0; --bit) {
            const uint32_t p = bit - 1u;
            const uint64_t carry = (p >= shiftBits) ? ((num >> (p - shiftBits)) & 1ull) : 0ull;
            r = (r << 1) | carry;
            q <<= 1;
            if (r >= den) {
                r -= den;
                q |= 1ull;
            }
        }
        if (r != 0) {
            ++q;
        }
        return FastRatio64{q, s};
    }

    constexpr uint64_t Apply(uint64_t x) const noexcept {
        return MulHi64(x, mul) >> shift;
    }
};

constexpr FastRatio64 kUsToSec = FastRatio64::Make(1, 1000000);
constexpr uint64_t kUsPerSec = 1000000ull;

constinit uint32_t sReady = 0;
constinit uint64_t sBootProcUs = 0;
constinit uint64_t sLastProcUs = 0;
constinit int64_t sBootSec = 0;
constinit int64_t sBootUsec = 0;

__attribute__((constructor(101))) void InitFastGettimeofday() {
    struct timeval tv{};
    if (_gettimeofday_r(_REENT, &tv, nullptr) != 0) {
        return;
    }
    const uint64_t nowUs = static_cast<uint64_t>(sceKernelGetProcessTimeWide());
    sBootSec = static_cast<int64_t>(tv.tv_sec);
    sBootUsec = static_cast<int64_t>(tv.tv_usec);
    sBootProcUs = nowUs;
    __atomic_store_n(&sLastProcUs, nowUs, __ATOMIC_RELAXED);
    __atomic_store_n(&sReady, 1u, __ATOMIC_RELEASE);
}

uint64_t MonotonicProcUs() noexcept {
    uint64_t prev = __atomic_load_n(&sLastProcUs, __ATOMIC_RELAXED);
    if (__builtin_expect(prev == 0ull, 0)) {
        const uint64_t seed = static_cast<uint64_t>(sceKernelGetProcessTimeWide());
        uint64_t expected = 0ull;
        if (__atomic_compare_exchange_n(&sLastProcUs, &expected, seed, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            prev = seed;
        } else {
            prev = expected;
        }
    }
    const uint32_t low = static_cast<uint32_t>(sceKernelGetProcessTimeLow());
    for (;;) {
        const int32_t delta = static_cast<int32_t>(low - static_cast<uint32_t>(prev));
        if (__builtin_expect(delta > 0, 1)) {
            const uint64_t cand = prev + static_cast<uint64_t>(delta);
            if (__atomic_compare_exchange_n(&sLastProcUs, &prev, cand, true,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
                return cand;
            }
            continue;
        }
        if (delta == 0 || __builtin_expect(delta >= -0x04000000, 1)) {
            return prev;
        }
        const uint64_t wide = static_cast<uint64_t>(sceKernelGetProcessTimeWide());
        while (wide > prev &&
               !__atomic_compare_exchange_n(&sLastProcUs, &prev, wide, true,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        }
        return (wide > prev) ? wide : prev;
    }
}

}  // namespace

extern "C" int gettimeofday(struct timeval* __restrict tv, void* __restrict tz) {
    if (!tv || tz || __atomic_load_n(&sReady, __ATOMIC_ACQUIRE) == 0u) {
        return _gettimeofday_r(_REENT, tv, tz);
    }
    const uint64_t nowUs = MonotonicProcUs();
    const uint64_t deltaUs = (nowUs >= sBootProcUs) ? (nowUs - sBootProcUs) : 0ull;
    uint64_t dSec = kUsToSec.Apply(deltaUs);
    if (dSec * kUsPerSec > deltaUs) {
        --dSec;
    }
    uint64_t dUsec = deltaUs - dSec * kUsPerSec;
    while (dUsec >= kUsPerSec) {
        dUsec -= kUsPerSec;
        ++dSec;
    }
    int64_t sec = sBootSec + static_cast<int64_t>(dSec);
    int64_t usec = sBootUsec + static_cast<int64_t>(dUsec);
    if (usec >= static_cast<int64_t>(kUsPerSec)) {
        usec -= static_cast<int64_t>(kUsPerSec);
        ++sec;
    }
    tv->tv_sec = static_cast<time_t>(sec);
    tv->tv_usec = static_cast<suseconds_t>(usec);
    return 0;
}

#endif  // INFECTED_FAST_GETTIMEOFDAY
#endif  // __vita__
