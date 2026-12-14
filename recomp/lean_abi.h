// lean_abi.h - runtime ABI shared by the lean generator's output, the native hooks and the runtime.
//
// Everything the generated code needs from outside is declared here (the "contract"), plus the inline helpers whose
// semantics must equal PortableKit's interpreter exactly (arithmetic, FPU, unaligned access).  VFPU helpers are in
// lean_vfpu.h (included at the end).  Nothing in this file is game specific.
//
// Compile with:  -std=c++20 -fno-exceptions -fno-rtti -fno-math-errno -ffp-contract=off  (and -fwrapv is NOT required:
// the helpers never rely on signed overflow).
#pragma once

#include <stdint.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include "psprecomp/allegrex_context.hpp"

// NEON: real intrinsics on ARM; on x86-64 the tests can build the same code against tests/lean_neon_shim.h (-DLEAN_NEON_SHIM);
// otherwise the scalar fallbacks are used.
#if defined(__ARM_NEON)
#include <arm_neon.h>
#define LEAN_HAVE_NEON 1
#elif defined(LEAN_NEON_SHIM)
#include "lean_neon_shim.h"
#define LEAN_HAVE_NEON 1
#else
#define LEAN_HAVE_NEON 0
#endif

#define LEAN_INLINE inline __attribute__((always_inline))
#define LEAN_NOINLINE __attribute__((noinline))
#define LEAN_LIKELY(x) __builtin_expect(!!(x), 1)
#define LEAN_UNLIKELY(x) __builtin_expect(!!(x), 0)
#if defined(__clang__)
#define LEAN_ASSUME(x) __builtin_assume(x)
#elif defined(__GNUC__) && __GNUC__ >= 13
#define LEAN_ASSUME(x) __attribute__((assume(x)))
#else
#define LEAN_ASSUME(x) ((void)0)
#endif
#if defined(__GNUC__) || defined(__clang__)
#define LEAN_RESTRICT __restrict
#else
#define LEAN_RESTRICT
#endif

// call tracing for the differential tests' bisection mode (-DLEAN_TRACE): function entry address, mask of valid a0..a3, a0..a3
#ifdef LEAN_TRACE
extern "C" void lean_trace(uint32_t pc, uint32_t mask, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
#define LEAN_TRC(pc, mask, a0, a1, a2, a3) lean_trace(pc, mask, a0, a1, a2, a3)
#else
#define LEAN_TRC(...) ((void)0)
#endif

// ------------------------------------------------------------------------------------------------ the contract
//
// The runtime provides these symbols (and only these) to the generated corpus; the corpus provides
// g_lean_entry / g_lean_entry_count (liblean_*.a).
extern "C" {
extern psprecomp::AllegrexContext g_cpu;            // the one live register file (VFPU state, import/regfile marshalling)
#ifdef LEAN_X86_HARNESS
extern uint8_t* g_ram;                               // flat guest arena (non-const in test harness to match psprecomp/exec.hpp)
#else
extern uint8_t* const g_ram;                         // flat guest arena, 0x04200000 bytes, see LEAN_H
#endif
void pk_guest_call(uint32_t pc);                     // run the guest function at pc to its return, regfile convention on g_cpu
void pk_hle_call(uint32_t stub_pc);                  // HLE import; arguments / results in g_cpu (a0..a7, sp, f12..f19 -> v0, v1, f0)
[[noreturn]] void pk_fatal(const char* what, uint32_t pc);
void pk_yield(void);                                 // only referenced when the profile's yield list is non-empty
extern void (*const g_lean_entry[])();               // index (pc - 0x08804000) >> 2, nullptr = not a function start
extern const uint32_t g_lean_entry_count;
extern uint8_t g_lean_fast_ok;                       // 1 when g_lean_entry[] can be jumped to directly for jalr
}
#define PK_YIELD() pk_yield()

#define LEAN_BASE 0x08804000u

// 256-entry direct-mapped L1-resident jalr target cache (2 KiB on 32-bit ARM Vita).
// Single-threaded Core 0 guest execution only; bypassed whenever g_lean_fast_ok == 0.
struct LeanJalrSlot {
    uint32_t pc;
    void (*fn)();
};
inline LeanJalrSlot g_lean_jalr_cache[256] = {};

static LEAN_INLINE void lean_call_ind(uint32_t pc) {
    if (LEAN_LIKELY(g_lean_fast_ok != 0u)) {
        LeanJalrSlot& slot = g_lean_jalr_cache[(pc >> 2u) & 255u];
        if (LEAN_LIKELY(slot.pc == pc && slot.fn != nullptr)) {
            slot.fn();
            return;
        }
        const uint32_t delta = (pc & 0x1FFFFFFFu) - LEAN_BASE;
        const uint32_t idx = delta >> 2u;
        if (LEAN_LIKELY((delta & 3u) == 0u && idx < g_lean_entry_count)) {
            void (*const fn)() = g_lean_entry[idx];
            if (LEAN_LIKELY(fn != nullptr)) {
                slot.pc = pc;
                slot.fn = fn;
                fn();
                return;
            }
        }
    }
    pk_guest_call(pc);
}

// ------------------------------------------------------------------------------------------------ bits and floats
typedef uint32_t u32;
typedef int32_t s32;

static LEAN_INLINE float lean_u2f(uint32_t x) { return __builtin_bit_cast(float, x); }
static LEAN_INLINE uint32_t lean_f2u(float x) { return __builtin_bit_cast(uint32_t, x); }
static LEAN_INLINE double lean_u2d(uint32_t lo, uint32_t hi) {
    const uint64_t u = (uint64_t)lo | ((uint64_t)hi << 32);
    double d;
    memcpy(&d, &u, sizeof(d));
    return d;
}
static LEAN_INLINE uint64_t lean_d2u(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof(u));
    return u;
}
static LEAN_INLINE uint64_t lean_pk2(uint32_t lo, uint32_t hi) { return (uint64_t)lo | ((uint64_t)hi << 32); }
static LEAN_INLINE uint32_t lean_lo(uint64_t x) { return (uint32_t)x; }
static LEAN_INLINE uint32_t lean_hi(uint64_t x) { return (uint32_t)(x >> 32); }

// three return values (v0, v1, f0): AAPCS returns composites > 4 bytes in memory, which is fine for this rare form
struct lean_r3 { uint64_t a; uint32_t b; };

// ------------------------------------------------------------------------------------------------ guest memory
//
//   host(a) = g_ram + (a & 0x05FFFFFF)            (ARCHITECTURE.md section 1; one `bic` on ARM)
//
// Accesses are unchecked.  Integer accesses may be unaligned (ARMv7 ldr/str handle that; the helpers never let the
// compiler merge them into ldrd/ldm); float accesses assume word alignment (vldr/vstr), as the PSP faults otherwise.
#define LEAN_MASK 0x05FFFFFFu
typedef uint32_t __attribute__((may_alias, aligned(1))) lean_u32u;
typedef uint32_t __attribute__((may_alias, aligned(4))) lean_u32a;
typedef uint16_t __attribute__((may_alias, aligned(1))) lean_u16u;
typedef int16_t __attribute__((may_alias, aligned(1))) lean_s16u;
typedef int8_t __attribute__((may_alias)) lean_s8a;
typedef uint8_t __attribute__((may_alias)) lean_u8a;
typedef float __attribute__((may_alias, aligned(1))) lean_f32u;
typedef float __attribute__((may_alias, aligned(4))) lean_f32a;

static LEAN_INLINE uint8_t* lean_h(uint32_t a) {
    return static_cast<uint8_t*>(__builtin_assume_aligned(g_ram, 4)) + (a & LEAN_MASK);
}

// by guest address (masked)
static LEAN_INLINE uint32_t lean_lw(uint32_t a) { return *(const lean_u32u*)lean_h(a); }
static LEAN_INLINE uint32_t lean_lhu(uint32_t a) { return *(const lean_u16u*)lean_h(a); }
static LEAN_INLINE uint32_t lean_lh(uint32_t a) { return (uint32_t)(int32_t)*(const lean_s16u*)lean_h(a); }
static LEAN_INLINE uint32_t lean_lbu(uint32_t a) { return *(const lean_u8a*)lean_h(a); }
static LEAN_INLINE uint32_t lean_lb(uint32_t a) { return (uint32_t)(int32_t)*(const lean_s8a*)lean_h(a); }
static LEAN_INLINE float lean_lwc1(uint32_t a) { return *(const lean_f32a*)lean_h(a); }
static LEAN_INLINE void lean_sw(uint32_t a, uint32_t v) { *(lean_u32u*)lean_h(a) = v; }
static LEAN_INLINE void lean_sh(uint32_t a, uint32_t v) { *(lean_u16u*)lean_h(a) = (uint16_t)v; }
static LEAN_INLINE void lean_sb(uint32_t a, uint32_t v) { *(lean_u8a*)lean_h(a) = (uint8_t)v; }
static LEAN_INLINE void lean_swc1(uint32_t a, float v) { *(lean_f32a*)lean_h(a) = v; }

// by host pointer (stack-relative accesses: the mask was applied once to sp)
static LEAN_INLINE uint32_t lean_lw_p(const uint8_t* p) { return *(const lean_u32u*)p; }
static LEAN_INLINE uint32_t lean_lw_a4(const uint8_t* p) { return *(const lean_u32a*)__builtin_assume_aligned(p, 4); }
static LEAN_INLINE uint32_t lean_lhu_p(const uint8_t* p) { return *(const lean_u16u*)p; }
static LEAN_INLINE uint32_t lean_lh_p(const uint8_t* p) { return (uint32_t)(int32_t)*(const lean_s16u*)p; }
static LEAN_INLINE uint32_t lean_lbu_p(const uint8_t* p) { return *(const lean_u8a*)p; }
static LEAN_INLINE uint32_t lean_lb_p(const uint8_t* p) { return (uint32_t)(int32_t)*(const lean_s8a*)p; }
static LEAN_INLINE float lean_lwc1_p(const uint8_t* p) { return *(const lean_f32a*)__builtin_assume_aligned(p, 4); }
static LEAN_INLINE void lean_sw_p(uint8_t* p, uint32_t v) { *(lean_u32u*)p = v; }
static LEAN_INLINE void lean_sw_a4(uint8_t* p, uint32_t v) { *(lean_u32a*)__builtin_assume_aligned(p, 4) = v; }
static LEAN_INLINE void lean_sh_p(uint8_t* p, uint32_t v) { *(lean_u16u*)p = (uint16_t)v; }
static LEAN_INLINE void lean_sb_p(uint8_t* p, uint32_t v) { *(lean_u8a*)p = (uint8_t)v; }
static LEAN_INLINE void lean_swc1_p(uint8_t* p, float v) { *(lean_f32a*)__builtin_assume_aligned(p, 4) = v; }

// lwl / lwr / swl / swr, exactly the interpreter's (GuestMemory::aot_load_word_left ...) formulas on aligned words
static LEAN_INLINE uint32_t lean_lwl(uint32_t a, uint32_t existing) {
    const uint32_t shift = (a & 3u) * 8u;
    const uint32_t w = lean_lw(a & ~3u);
    return (existing & (0x00FFFFFFu >> shift)) | (w << (24u - shift));
}
static LEAN_INLINE uint32_t lean_lwr(uint32_t a, uint32_t existing) {
    const uint32_t shift = (a & 3u) * 8u;
    const uint32_t w = lean_lw(a & ~3u);
    return (existing & (0xFFFFFF00u << (24u - shift))) | (w >> shift);
}
static LEAN_INLINE void lean_swl(uint32_t a, uint32_t v) {
    const uint32_t shift = (a & 3u) * 8u;
    const uint32_t w = lean_lw(a & ~3u);
    lean_sw(a & ~3u, (v >> (24u - shift)) | (w & (0xFFFFFF00u << shift)));
}
static LEAN_INLINE void lean_swr(uint32_t a, uint32_t v) {
    const uint32_t shift = (a & 3u) * 8u;
    const uint32_t w = lean_lw(a & ~3u);
    lean_sw(a & ~3u, (v << shift) | (w & (0x00FFFFFFu >> (24u - shift))));
}
// fused lwr/lwl (swr/swl) pair: one unaligned word access at `a` = the lwr address
static LEAN_INLINE uint32_t lean_ulw(uint32_t a) { return lean_lw(a); }
static LEAN_INLINE void lean_usw(uint32_t a, uint32_t v) { lean_sw(a, v); }

// ------------------------------------------------------------------------------------------------ integer helpers
static LEAN_INLINE uint32_t lean_rotr(uint32_t x, uint32_t n) { n &= 31u; return (x >> n) | (x << ((32u - n) & 31u)); }
static LEAN_INLINE uint32_t lean_clz(uint32_t x) { return x ? (uint32_t)__builtin_clz(x) : 32u; }
static LEAN_INLINE uint32_t lean_clo(uint32_t x) { return lean_clz(~x); }
static LEAN_INLINE uint32_t lean_bitrev(uint32_t v) {
#if defined(__arm__) && (__ARM_ARCH >= 7 || defined(__ARM_ARCH_6T2__))
    uint32_t r;
    asm("rbit %0, %1" : "=r"(r) : "r"(v));
    return r;
#else
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
    return (v >> 16) | (v << 16);
#endif
}
static LEAN_INLINE uint32_t lean_wsbh(uint32_t v) {
#if defined(__arm__) && (__ARM_ARCH >= 6)
    uint32_t r;
    asm("rev16 %0, %1" : "=r"(r) : "r"(v));
    return r;
#else
    return ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
#endif
}
static LEAN_INLINE uint32_t lean_wsbw(uint32_t v) { return __builtin_bswap32(v); }
static LEAN_INLINE uint32_t lean_seb(uint32_t v) { return (uint32_t)(int32_t)(int8_t)(uint8_t)v; }
static LEAN_INLINE uint32_t lean_seh(uint32_t v) { return (uint32_t)(int32_t)(int16_t)(uint16_t)v; }
static LEAN_INLINE uint32_t lean_sra(uint32_t v, uint32_t n) { return (uint32_t)((int32_t)v >> (n & 31u)); }
static LEAN_INLINE uint32_t lean_slt(uint32_t a, uint32_t b) { return (int32_t)a < (int32_t)b; }
static LEAN_INLINE uint32_t lean_max(uint32_t a, uint32_t b) { return (int32_t)a > (int32_t)b ? a : b; }
static LEAN_INLINE uint32_t lean_min(uint32_t a, uint32_t b) { return (int32_t)a < (int32_t)b ? a : b; }
static LEAN_INLINE uint32_t lean_ext(uint32_t rs, uint32_t pos, uint32_t size) {
    const uint32_t mask = size >= 32u ? 0xFFFFFFFFu : ((1u << size) - 1u);
    return (rs >> pos) & mask;
}
static LEAN_INLINE uint32_t lean_ins(uint32_t rt, uint32_t rs, uint32_t pos, uint32_t msb) {
    const uint32_t size = msb >= pos ? msb - pos + 1u : 0u;
    const uint32_t smask = size >= 32u ? 0xFFFFFFFFu : (size == 0u ? 0u : ((1u << size) - 1u));
    const uint32_t dmask = smask << pos;
    return (rt & ~dmask) | ((rs & smask) << pos);
}
// multiply / divide: hi and lo by reference
static LEAN_INLINE void lean_mult(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const int64_t p = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
    lo = (uint32_t)(uint64_t)p; hi = (uint32_t)((uint64_t)p >> 32);
}
static LEAN_INLINE void lean_multu(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const uint64_t p = (uint64_t)a * (uint64_t)b;
    lo = (uint32_t)p; hi = (uint32_t)(p >> 32);
}
static LEAN_INLINE void lean_madd(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const int64_t p = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
    const uint64_t r = (((uint64_t)hi << 32) | lo) + (uint64_t)p;
    lo = (uint32_t)r; hi = (uint32_t)(r >> 32);
}
static LEAN_INLINE void lean_msub(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const int64_t p = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
    const uint64_t r = (((uint64_t)hi << 32) | lo) - (uint64_t)p;
    lo = (uint32_t)r; hi = (uint32_t)(r >> 32);
}
static LEAN_INLINE void lean_maddu(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const uint64_t r = (((uint64_t)hi << 32) | lo) + (uint64_t)a * (uint64_t)b;
    lo = (uint32_t)r; hi = (uint32_t)(r >> 32);
}
static LEAN_INLINE void lean_msubu(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const uint64_t r = (((uint64_t)hi << 32) | lo) - (uint64_t)a * (uint64_t)b;
    lo = (uint32_t)r; hi = (uint32_t)(r >> 32);
}
static LEAN_INLINE void lean_div(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    const int32_t x = (int32_t)a, y = (int32_t)b;
    if (y == 0) { lo = x >= 0 ? 0xFFFFFFFFu : 1u; hi = (uint32_t)x; }
    else if (x == INT32_MIN && y == -1) { lo = 0x80000000u; hi = 0u; }
    else { lo = (uint32_t)(x / y); hi = (uint32_t)(x % y); }
}
static LEAN_INLINE void lean_divu(uint32_t a, uint32_t b, uint32_t& hi, uint32_t& lo) {
    if (b == 0u) { lo = 0xFFFFFFFFu; hi = a; }
    else { lo = a / b; hi = a % b; }
}
// add / sub trap on signed overflow in the interpreter (arithmetic_overflow -> stop)
static LEAN_INLINE uint32_t lean_add_trap(uint32_t a, uint32_t b, uint32_t pc) {
    int32_t r;
    if (__builtin_add_overflow((int32_t)a, (int32_t)b, &r)) pk_fatal("arithmetic overflow (add)", pc);
    return (uint32_t)r;
}
static LEAN_INLINE uint32_t lean_sub_trap(uint32_t a, uint32_t b, uint32_t pc) {
    int32_t r;
    if (__builtin_sub_overflow((int32_t)a, (int32_t)b, &r)) pk_fatal("arithmetic overflow (sub)", pc);
    return (uint32_t)r;
}

// ------------------------------------------------------------------------------------------------ FPU
// mul.s: the interpreter produces a quiet NaN (0x7FC00000) for inf * 0; ARM VFPv3/ASIMD does that directly in hardware.
static LEAN_INLINE float lean_mul_s(float a, float b) {
#if defined(__arm__) || defined(__aarch64__)
    return a * b;
#else
    if ((__builtin_isinf(a) && b == 0.0f) || (__builtin_isinf(b) && a == 0.0f)) return lean_u2f(0x7FC00000u);
    return a * b;
#endif
}
static LEAN_INLINE float lean_abs_s(float a) { return lean_u2f(lean_f2u(a) & 0x7FFFFFFFu); }
static LEAN_INLINE float lean_neg_s(float a) { return lean_u2f(lean_f2u(a) ^ 0x80000000u); }
static LEAN_INLINE float lean_sqrt_s(float a) { return __builtin_sqrtf(a); }

// c.cond.s -> condition flag.  cond = low four bits of the instruction word (the interpreter's evaluate_fpu_compare)
template <uint32_t Cond>
static LEAN_INLINE uint32_t lean_fcmp(float fs, float ft) {
    // every form maps onto one VFP condition (NaN makes <, <=, >, >=, == false): no explicit unordered test
    switch (Cond & 0xFu) {
    case 0: case 8: return 0u;
    case 1: case 9: return __builtin_isunordered(fs, ft);
    case 2: case 10: return fs == ft;
    case 3: case 11: return !(fs < ft || fs > ft);          // unordered or equal
    case 4: case 12: return fs < ft;
    case 5: case 13: return !(fs >= ft);                    // unordered or less
    case 6: case 14: return fs <= ft;
    default: return !(fs > ft);                             // unordered or less-or-equal
    }
}

// float -> word conversions (AllegrexContext::fpu_float_to_word): modes 0 round(floor(x+.5)) 1 trunc 2 ceil 3 floor 4 cvt (fcr31)
static LEAN_INLINE uint32_t lean_clamp_word(double v) {
    constexpr double lo = -2147483648.0, hi = 2147483647.0;
    if (v <= lo) return 0x80000000u;
    if (v >= hi) return 0x7FFFFFFFu;
    return (uint32_t)(int32_t)v;
}
static LEAN_INLINE uint32_t lean_nonfinite_word(float v) {
    return (__builtin_isinf(v) && __builtin_signbit(v)) ? 0x80000000u : 0x7FFFFFFFu;
}
static LEAN_INLINE double lean_round_even(double v) {
    const double lower = __builtin_floor(v);
    const double fraction = v - lower;
    if (fraction < 0.5) return lower;
    if (fraction > 0.5) return lower + 1.0;
    const int64_t integral = (int64_t)lower;
    return (integral & 1) == 0 ? lower : lower + 1.0;
}
static LEAN_INLINE uint32_t lean_trunc_w(float v) {
#if defined(__arm__) && defined(__VFP_FP__) && !defined(__SOFTFP__)
    // ARMv7 VFP vcvt.s32.f32 truncates toward zero and saturates ±inf/overflow to 0x7FFFFFFF/0x80000000;
    // only NaN differs (VFP produces 0, Allegrex TRUNC.W.S produces 0x7FFFFFFF).
    if (LEAN_UNLIKELY(v != v)) return 0x7FFFFFFFu;
    float tmp;
    asm("vcvt.s32.f32 %0, %1" : "=t"(tmp) : "t"(v));
    return lean_f2u(tmp);
#else
    if (!__builtin_isfinite(v)) return lean_nonfinite_word(v);
    if (v >= 2147483648.0f) return 0x7FFFFFFFu;
    if (v <= -2147483648.0f) return 0x80000000u;
    return (uint32_t)(int32_t)v;
#endif
}
static LEAN_INLINE uint32_t lean_round_w(float v) {
    if (LEAN_UNLIKELY(v != v || v >= 2147483648.0f)) return 0x7FFFFFFFu;
    if (LEAN_UNLIKELY(v <= -2147483648.0f)) return 0x80000000u;
    const int32_t i = (int32_t)v;
    const float frac = v - (float)i;  // exact for all |v| < 2^23; 0 for |v| >= 2^23 (already integral)
    if (frac >= 0.5f) return (uint32_t)(i + 1);
    if (frac < -0.5f) return (uint32_t)(i - 1);
    return (uint32_t)i;
}
static LEAN_INLINE uint32_t lean_ceil_w(float v) {
    if (LEAN_UNLIKELY(v != v || v >= 2147483648.0f)) return 0x7FFFFFFFu;
    if (LEAN_UNLIKELY(v <= -2147483648.0f)) return 0x80000000u;
    const int32_t i = (int32_t)v;
    return (uint32_t)(v > (float)i ? i + 1 : i);
}
static LEAN_INLINE uint32_t lean_floor_w(float v) {
    if (LEAN_UNLIKELY(v != v || v >= 2147483648.0f)) return 0x7FFFFFFFu;
    if (LEAN_UNLIKELY(v <= -2147483648.0f)) return 0x80000000u;
    const int32_t i = (int32_t)v;
    return (uint32_t)(v < (float)i ? i - 1 : i);
}
static LEAN_INLINE uint32_t lean_cvt_w(float v) {
    const uint32_t rm = g_cpu.fcr31 & 3u;
    if (rm == 1u) return lean_trunc_w(v);
    if (rm == 2u) return lean_ceil_w(v);
    if (rm == 3u) return lean_floor_w(v);
    if (LEAN_UNLIKELY(v != v || v >= 2147483648.0f)) return 0x7FFFFFFFu;
    if (LEAN_UNLIKELY(v <= -2147483648.0f)) return 0x80000000u;
    const int32_t i = (int32_t)v;
    const float frac = v - (float)i;
    if (frac > 0.5f) return (uint32_t)(i + 1);
    if (frac < -0.5f) return (uint32_t)(i - 1);
    if (frac == 0.5f) return (uint32_t)((i & 1) ? i + 1 : i);
    if (frac == -0.5f) return (uint32_t)((i & 1) ? i - 1 : i);
    return (uint32_t)i;
}
static LEAN_INLINE float lean_cvt_s_w(uint32_t bits) { return (float)(int32_t)bits; }

// cfc1 / ctc1 (only $31 exists).  The condition flag lives in a local (`cc`); the rest of fcr31 in g_cpu.fcr31.
static LEAN_INLINE uint32_t lean_cfc1(uint32_t cc) { return (g_cpu.fcr31 & ~(1u << 23)) | ((cc & 1u) << 23); }
static LEAN_INLINE uint32_t lean_ctc1(uint32_t v) { g_cpu.fcr31 = v & 0x0181FFFFu; return (g_cpu.fcr31 >> 23) & 1u; }

// ------------------------------------------------------------------------------------------------ native hooks
// Replacements of guest library functions, verified against their disassembly (see recomp/README.md).  Each hook is
// switched off per function with g_lean_hook_off (bit set = hook disabled; lean_init_hooks_from_env() sets it from the
// environment variable LEAN_NO_HOOKS="memcpy,memset,strcmp" or "all").
extern "C" uint32_t g_lean_hook_off;
extern "C" void lean_init_hooks_from_env(void);
enum : uint32_t {
    LEAN_HOOK_MEMCPY = 1u,
    LEAN_HOOK_MEMSET = 2u,
    LEAN_HOOK_STRCMP = 4u,
    LEAN_HOOK_STRLEN = 8u,
    LEAN_HOOK_STRCPY = 16u,
    LEAN_HOOK_MEMZERO_CHECK = 32u,
    LEAN_HOOK_HIGHBIT9 = 64u,
    LEAN_HOOK_SOFTFP = 128u,
    LEAN_HOOK_LIBM = 256u
};

// ranges are handled natively only when they stay inside one 16 MiB window (no mask wrap, no 32-bit overflow)
static LEAN_INLINE bool lean_range_ok(uint32_t a, uint32_t n) { return n != 0u && (a + n - 1u) >= a && ((a ^ (a + n - 1u)) >> 24) == 0u; }

// 0x08A2F228: byte loop, forward, `n` iterations; returns dst.  When dst lies above src inside the copied range the
// guest loop re-reads its own output (pattern fill), so that case stays a byte loop.
static inline uint32_t lean_hook_memcpy(uint32_t dst, uint32_t src, uint32_t n) {
    if (n == 0u) return dst;
    if (LEAN_LIKELY(lean_range_ok(dst, n) && lean_range_ok(src, n))) {
        LEAN_ASSUME(n > 0u);
        uint8_t* d = lean_h(dst); const uint8_t* s = lean_h(src);
        if (d > s && (uintptr_t)(d - s) < n) { for (uint32_t i = 0; i < n; ++i) d[i] = s[i]; }
        else if (d + n <= s || s + n <= d) {
            uint8_t* LEAN_RESTRICT rd = d;
            const uint8_t* LEAN_RESTRICT rs = s;
            memcpy(rd, rs, n);
        } else memmove(d, s, n);
        return dst;
    }
    for (uint32_t i = 0; i < n; ++i) lean_sb(dst + i, lean_lbu(src + i));
    return dst;
}
// 0x08A2F2FC: stores the low byte of a1, n times; returns dst
static inline uint32_t lean_hook_memset(uint32_t dst, uint32_t c, uint32_t n) {
    if (n == 0u) return dst;
    if (LEAN_LIKELY(lean_range_ok(dst, n))) {
        LEAN_ASSUME(n > 0u);
        uint8_t* LEAN_RESTRICT rd = lean_h(dst);
        memset(rd, (int)(c & 0xFFu), n);
        return dst;
    }
    for (uint32_t i = 0; i < n; ++i) lean_sb(dst + i, c);
    return dst;
}
// 0x08A2F47C: compares bytes, stops at a differing byte or a NUL in s1; returns lbu(s1) - lbu(s2) at that point
static inline uint32_t lean_hook_strcmp(uint32_t a, uint32_t b) {
    const uint32_t ra = 0x01000000u - (a & 0x00FFFFFFu);
    const uint32_t rb = 0x01000000u - (b & 0x00FFFFFFu);
    const uint32_t safe = ra < rb ? ra : rb;
    const uint8_t* p = lean_h(a);
    const uint8_t* q = lean_h(b);
    uint32_t i = 0u;
    for (; i + 4u <= safe; i += 4u) {
        const uint32_t wp = *(const lean_u32u*)(p + i);
        const uint32_t wq = *(const lean_u32u*)(q + i);
        if (wp != wq || (((wp - 0x01010101u) & ~wp & 0x80808080u) != 0u)) break;
    }
    for (; i < safe; ++i) {
        const uint32_t x = p[i];
        const uint32_t y = q[i];
        if (x != y || x == 0u) return x - y;
    }
    a += safe; b += safe;
    for (;;) {
        const uint32_t x = lean_lbu(a);
        const uint32_t y = lean_lbu(b);
        if (x != y || x == 0u) return x - y;
        ++a; ++b;
    }
}
// 0x08A2F53C: standard strlen; scans forward for NUL and returns byte length
static inline uint32_t lean_hook_strlen(uint32_t s) {
    const uint32_t safe = 0x01000000u - (s & 0x00FFFFFFu);
    const uint8_t* p = lean_h(s);
    const void* nul = memchr(p, 0, safe);
    if (LEAN_LIKELY(nul != nullptr)) return (uint32_t)((const uint8_t*)nul - p);
    uint32_t n = safe;
    while (lean_lbu(s + n) != 0u) ++n;
    return n;
}
// 0x08A2F4B0: forward byte copy including NUL terminator; returns original dst
static inline uint32_t lean_hook_strcpy(uint32_t dst, uint32_t src) {
    const uint32_t safe_s = 0x01000000u - (src & 0x00FFFFFFu);
    const uint8_t* s = lean_h(src);
    const void* nul = memchr(s, 0, safe_s);
    if (LEAN_LIKELY(nul != nullptr)) {
        const uint32_t n = (uint32_t)((const uint8_t*)nul - s) + 1u;
        if (LEAN_LIKELY(lean_range_ok(dst, n))) {
            uint8_t* d = lean_h(dst);
            if (!(d > s && (uintptr_t)(d - s) < n)) {
                if (d + n <= s || s + n <= d) {
                    uint8_t* LEAN_RESTRICT rd = d;
                    const uint8_t* LEAN_RESTRICT rs = s;
                    memcpy(rd, rs, n);
                } else memmove(d, s, n);
                return dst;
            }
        }
    }
    uint32_t i = 0u;
    for (;;) {
        const uint32_t b = lean_lbu(src + i);
        lean_sb(dst + i, b);
        if (b == 0u) break;
        ++i;
    }
    return dst;
}
// 0x08987248: sums `n` unsigned bytes starting at `ptr` (mod 2^32) and returns (sum == 0).
// For n <= 0x01010101 (255 * n < 2^32) the sum cannot wrap, so sum == 0 iff every byte is zero.
static inline uint32_t lean_hook_memzero_check(uint32_t ptr, uint32_t n) {
    if (n == 0u) return 1u;
    if (LEAN_LIKELY(n <= 0x01010101u && lean_range_ok(ptr, n))) {
        const uint8_t* p = lean_h(ptr);
        uint32_t i = 0u;
#if defined(__ARM_NEON)
        while (i + 16u <= n) {
            const uint64x2_t v64 = vreinterpretq_u64_u8(vld1q_u8(p + i));
            if ((vgetq_lane_u64(v64, 0) | vgetq_lane_u64(v64, 1)) != 0ull) return 0u;
            i += 16u;
        }
#else
        while (i + 8u <= n) {
            uint64_t w;
            memcpy(&w, p + i, 8u);
            if (w != 0ull) return 0u;
            i += 8u;
        }
#endif
        for (; i < n; ++i) if (p[i] != 0u) return 0u;
        return 1u;
    }
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < n; ++i) sum += lean_lbu(ptr + i);
    return sum == 0u ? 1u : 0u;
}
// 0x08A24A98: returns highest bit index k in 9..1 set in x, else 0.
static inline uint32_t lean_hook_highbit9(uint32_t x) {
    const uint32_t m = x & 0x3FEu;
    return m ? (31u - (uint32_t)__builtin_clz(m)) : 0u;
}

// Soft-double / 64-bit integer division hooks (LEAN_HOOK_SOFTFP)
static inline uint64_t lean_hook_adddf3(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    return lean_d2u(lean_u2d(a0, a1) + lean_u2d(a2, a3));
}
static inline uint64_t lean_hook_subdf3(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    return lean_d2u(lean_u2d(a0, a1) - lean_u2d(a2, a3));
}
static inline uint64_t lean_hook_muldf3(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    return lean_d2u(lean_u2d(a0, a1) * lean_u2d(a2, a3));
}
static inline uint64_t lean_hook_divdf3(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    return lean_d2u(lean_u2d(a0, a1) / lean_u2d(a2, a3));
}
static inline uint64_t lean_hook_extendsfdf2(float f) {
    return lean_d2u((double)f);
}
static inline uint64_t lean_hook_truncdfsf2_pk(uint32_t a0, uint32_t a1) {
    return lean_pk2(0u, lean_f2u((float)lean_u2d(a0, a1)));
}
static inline uint64_t lean_hook_floatsidf(uint32_t a0) {
    return lean_d2u((double)(int32_t)a0);
}
static inline uint64_t lean_hook_negdf2(uint32_t a0, uint32_t a1) {
    const double d = lean_u2d(a0, a1);
    return d != d ? ((uint64_t)a0 | ((uint64_t)(a1 | 0x00080000u) << 32)) : lean_d2u(-d);
}
static inline uint32_t lean_hook_fixdfsi(uint32_t a0, uint32_t a1) {
    const double d = lean_u2d(a0, a1);
    if (d != d) return 0u;
    if (d >= 2147483648.0) return 0x7FFFFFFFu;
    if (d <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)d;
}
static inline uint32_t lean_hook_cmpdf2_ge(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    const double a = lean_u2d(a0, a1), b = lean_u2d(a2, a3);
    if (a == b) return 0u;
    if (a < b) return 0xFFFFFFFFu;
    return 1u;
}
static inline uint32_t lean_hook_gtdf2(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    const double a = lean_u2d(a0, a1), b = lean_u2d(a2, a3);
    if (a == b) return 0u;
    if (a > b) return 1u;
    return 0xFFFFFFFFu;
}
static inline uint64_t lean_hook_udivdi3(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    const uint64_t b = (uint64_t)a2 | ((uint64_t)a3 << 32);
    return b ? (((uint64_t)a0 | ((uint64_t)a1 << 32)) / b) : 0ull;
}
static inline uint64_t lean_hook_divdi3(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    const int64_t a = (int64_t)((uint64_t)a0 | ((uint64_t)a1 << 32));
    const int64_t b = (int64_t)((uint64_t)a2 | ((uint64_t)a3 << 32));
    if (b == 0) return 0ull;
    if (a == INT64_MIN && b == -1) return (uint64_t)INT64_MIN;
    return (uint64_t)(a / b);
}

// Inline Cephes single-precision sin/cos: Cody-Waite 3-constant reduction + degree-7/6 minimax for |x| < 8192
// (pure float mul/add, deterministic under -ffp-contract=off), with exact libm fallback for |x| >= 8192, NaN, and Inf.
static LEAN_INLINE float lean_fast_sincos_core(float x, bool want_cos) {
    constexpr float DP1 = 0.78515625f;
    constexpr float DP2 = 2.4187564849853515625e-4f;
    constexpr float DP3 = 3.77489497744594108e-8f;
    const uint32_t u = lean_f2u(x);
    bool sign = false;
    if (u & 0x80000000u) {
        x = -x;
        sign = !want_cos;  // cos is even
    }
    int j = (int)(x * 1.27323954473516f);  // x * 4/pi, truncated (x >= 0)
    j = (j + 1) & ~1;                      // round to an even octant
    const float y = (float)j;
    j &= 7;
    if (j > 3) {
        j -= 4;
        sign = !sign;
    }
    if (want_cos && j > 1) sign = !sign;
    x = ((x - y * DP1) - y * DP2) - y * DP3;
    const float z = x * x;
    float r;
    if (want_cos ? (j == 0 || j == 3) : (j == 1 || j == 2)) {
        r = ((2.443315711809948e-5f * z - 1.388731625493765e-3f) * z + 4.166664568298827e-2f) * z * z - 0.5f * z + 1.0f;
    } else {
        r = ((-1.9515295891e-4f * z + 8.3321608736e-3f) * z - 1.6666654611e-1f) * z * x + x;
    }
    return sign ? -r : r;
}
static LEAN_INLINE float lean_fast_sinf(float x) {
    const uint32_t ax = lean_f2u(x) & 0x7FFFFFFFu;
    if (LEAN_LIKELY(ax < 0x46000000u)) return lean_fast_sincos_core(x, false);
    return sinf(x);
}
static LEAN_INLINE float lean_fast_cosf(float x) {
    const uint32_t ax = lean_f2u(x) & 0x7FFFFFFFu;
    if (LEAN_LIKELY(ax < 0x46000000u)) return lean_fast_sincos_core(x, true);
    return cosf(x);
}

// Native libm hooks (LEAN_HOOK_LIBM)
static inline uint64_t lean_hook_sqrtf_pk(float x) {
    return lean_pk2(0u, lean_f2u(sqrtf(x)));
}
static inline uint64_t lean_hook_cosf_pk(float x) {
    const uint32_t ax = lean_f2u(x) & 0x7FFFFFFFu;
    return lean_pk2(0u, lean_f2u(LEAN_UNLIKELY(ax >= 0x7F800000u) ? 0.0f : lean_fast_cosf(x)));
}
static inline float lean_hook_sinf(float x) {
    const uint32_t ax = lean_f2u(x) & 0x7FFFFFFFu;
    return LEAN_UNLIKELY(ax >= 0x7F800000u) ? 0.0f : lean_fast_sinf(x);
}
static inline float lean_hook_tanf(float x) {
    const uint32_t ax = lean_f2u(x) & 0x7FFFFFFFu;
    return LEAN_UNLIKELY(ax >= 0x7F800000u) ? 0.0f : tanf(x);
}
static inline float lean_hook_fabsf(float x) {
    return fabsf(x);
}
static inline uint64_t lean_hook_atan2f_pk(float y, float x) {
    return lean_pk2(0u, lean_f2u(atan2f(y, x)));
}
static inline float lean_hook_atanf(float x) {
    return atanf(x);
}
static inline float lean_hook_logf(float x) {
    return logf(x);
}
static inline float lean_hook_powf(float x, float y) {
    return powf(x, y);
}
static inline float lean_hook_acosf(float x) {
    return acosf(x);
}
static inline uint64_t lean_hook_asinf_pk(float x) {
    return lean_pk2(0u, lean_f2u(asinf(x)));
}
static inline float lean_hook_floorf(float x) {
    return floorf(x);
}
static inline uint64_t lean_hook_fabs(uint32_t a0, uint32_t a1) {
    return (uint64_t)a0 | ((uint64_t)(a1 & 0x7FFFFFFFu) << 32);
}
static inline uint64_t lean_hook_sqrt(uint32_t a0, uint32_t a1) {
    return lean_d2u(sqrt(lean_u2d(a0, a1)));
}
static inline uint64_t lean_hook_pow(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    return lean_d2u(pow(lean_u2d(a0, a1), lean_u2d(a2, a3)));
}
static inline uint64_t lean_hook_log(uint32_t a0, uint32_t a1) {
    return lean_d2u(log(lean_u2d(a0, a1)));
}
static inline uint64_t lean_hook_exp(uint32_t a0, uint32_t a1) {
    return lean_d2u(exp(lean_u2d(a0, a1)));
}
static inline uint64_t lean_hook_acos(uint32_t a0, uint32_t a1) {
    return lean_d2u(acos(lean_u2d(a0, a1)));
}
static inline uint64_t lean_hook_asin(uint32_t a0, uint32_t a1) {
    return lean_d2u(asin(lean_u2d(a0, a1)));
}
static inline uint64_t lean_hook_fmod(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    return lean_d2u(fmod(lean_u2d(a0, a1), lean_u2d(a2, a3)));
}
static inline uint64_t lean_hook_floor(uint32_t a0, uint32_t a1) {
    return lean_d2u(floor(lean_u2d(a0, a1)));
}

// function-entry check of the VFPU prefix assumption (lean_vfpu_fast.h): only in the test build (-DLEAN_CHECK_VFPU_ENTRY)
#ifdef LEAN_CHECK_VFPU_ENTRY
#define LEAN_VFPU_ENTRY_CHECK(pc) do { if (g_cpu.vfpu_ctrl[0] != 0xE4u || g_cpu.vfpu_ctrl[1] != 0xE4u || g_cpu.vfpu_ctrl[2] != 0u) pk_fatal("VFPU prefix pending at function entry", (pc)); } while (0)
#else
#define LEAN_VFPU_ENTRY_CHECK(pc) ((void)0)
#endif

#include "lean_vfpu.h"
#include "lean_vfpu_fast.h"
