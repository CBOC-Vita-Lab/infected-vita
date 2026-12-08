// lean_vfpu_fast.h - VFPU lowering, step 2: instruction forms specialised on a statically known prefix state.
//
// The generator tracks the S / T / D prefix registers (vfpu_ctrl[0..2]) through the control flow graph of every function
// (leangen/vfpu.py).  Where all three are known at an instruction, it calls the form below instead of the generic
// lean_vf:: helper:
//
//     lean_vk::vdot<W, S, T, D>();        W = the instruction word, S / T / D = the prefix values in force
//
// Everything that depends on W, S, T or D is a constant expression, so the lane mapping, the prefix swizzle / abs / negate /
// constants, the saturation and the write mask all fold away, lanes are read from and written to g_cpu.vfpu at constant
// offsets, and no prefix register is loaded.  The only memory traffic left is the one the guest instruction performs.
// Contiguous column quads (lv.q, sv.q, vadd / vsub / vmul, vdot, vscl on C-registers, vmmul on M-registers) use NEON when
// __ARM_NEON is defined (and the x86 test shim when LEAN_NEON_SHIM is defined); everywhere else the scalar code is used.
//
// The invariant that makes this valid: g_cpu.vfpu_ctrl always holds the architectural prefix values.  A prefix is stored
// when it is set (vpfx), and an instruction that consumes prefixes stores the defaults back unless the static state already
// is the default (Eat<>).  The tracked state at a function entry and after a call is the default state (the guest compiler
// never leaves a prefix pending across a call); the x86 test build checks that (LEAN_VFPU_ENTRY_CHECK in lean_abi.h).
//
// Every form is the same computation as the corresponding lean_vf:: helper (which is PortableKit's interpreter code), in the
// same floating-point evaluation order; tests/vfpu_test.cpp checks them against each other and against the interpreter.
//
// Included from lean_abi.h; do not include directly.
#pragma once

#include <math.h>
#include <type_traits>

namespace lean_vk {

using psprecomp::AllegrexContext;

static constexpr uint32_t kS0 = 0xE4u, kT0 = 0xE4u, kD0 = 0u;      // prefix registers after reset ("eat")
static constexpr float kPfxConst[8] = {0.0f, 1.0f, 2.0f, 0.5f, 3.0f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f};

// ---------------------------------------------------------------------------------------------------- field decoding
constexpr uint32_t Len(uint32_t w) { return (((w >> 7u) & 1u) | (((w >> 15u) & 1u) << 1u)) + 1u; }
constexpr uint32_t Vd(uint32_t w) { return w & 0x7Fu; }
constexpr uint32_t Vs(uint32_t w) { return (w >> 8u) & 0x7Fu; }
constexpr uint32_t Vt(uint32_t w) { return (w >> 16u) & 0x7Fu; }
// index of lane `lane` of vector register `reg` of length `len` in g_cpu.vfpu
constexpr uint32_t Ix(uint32_t reg, uint32_t len, uint32_t lane) {
    return static_cast<uint32_t>(AllegrexContext::vfpu_vector_lane_index(reg, len, lane));
}
constexpr bool Contig2(uint32_t reg) {
    return Ix(reg, 2, 1) == Ix(reg, 2, 0) + 1;
}
constexpr bool Contig3(uint32_t reg) {
    return Ix(reg, 3, 1) == Ix(reg, 3, 0) + 1 && Ix(reg, 3, 2) == Ix(reg, 3, 0) + 2;
}
constexpr bool Contig4(uint32_t reg) {
    return Ix(reg, 4, 1) == Ix(reg, 4, 0) + 1 && Ix(reg, 4, 2) == Ix(reg, 4, 0) + 2 && Ix(reg, 4, 3) == Ix(reg, 4, 0) + 3;
}
// index of element (j, i) of matrix register `reg` of side `side` (AllegrexContext::read_vfpu_matrix)
constexpr uint32_t MIx(uint32_t reg, uint32_t side, uint32_t j, uint32_t i) {
    const uint32_t matrix = (reg >> 2u) & 7u, column = reg & 3u;
    bool transpose = ((reg >> 5u) & 1u) != 0u;
    uint32_t row = 0u;
    if (side == 1u) { transpose = false; row = (reg >> 5u) & 3u; }
    else if (side == 2u || side == 4u) row = (reg >> 5u) & 2u;
    else if (side == 3u) row = (reg >> 6u) & 1u;
    const uint32_t base = matrix * 16u;
    return transpose ? base + (((row + i) & 3u) * 4u + ((column + j) & 3u)) : base + (((column + j) & 3u) * 4u + ((row + i) & 3u));
}
// a side-3 matrix register stored with element (j, i) at base + 4 j + i (M-registers) or 4 i + j (E-registers)
constexpr bool ContigM3(uint32_t reg) {
    for (uint32_t j = 0; j < 3; ++j)
        for (uint32_t i = 0; i < 3; ++i)
            if (MIx(reg, 3, j, i) != MIx(reg, 3, 0, 0) + j * 4u + i) return false;
    return true;
}
constexpr bool ContigM3T(uint32_t reg) {
    for (uint32_t j = 0; j < 3; ++j)
        for (uint32_t i = 0; i < 3; ++i)
            if (MIx(reg, 3, j, i) != MIx(reg, 3, 0, 0) + i * 4u + j) return false;
    return true;
}
// a side-4 matrix register that is stored as 16 consecutive floats with element (j, i) at 4 j + i
constexpr bool ContigM4(uint32_t reg) {
    for (uint32_t j = 0; j < 4; ++j)
        for (uint32_t i = 0; i < 4; ++i)
            if (MIx(reg, 4, j, i) != MIx(reg, 4, 0, 0) + j * 4u + i) return false;
    return true;
}
// a transposed side-4 matrix register stored as 16 consecutive floats with element (j, i) at 4 i + j (E-registers)
constexpr bool ContigM4T(uint32_t reg) {
    for (uint32_t j = 0; j < 4; ++j)
        for (uint32_t i = 0; i < 4; ++i)
            if (MIx(reg, 4, j, i) != MIx(reg, 4, 0, 0) + i * 4u + j) return false;
    return true;
}

static LEAN_INLINE float& V(uint32_t i) { return g_cpu.vfpu[i]; }
static LEAN_INLINE float F(uint32_t bits) { return __builtin_bit_cast(float, bits); }
static LEAN_INLINE uint32_t B(float x) { return __builtin_bit_cast(uint32_t, x); }

#if defined(__ARM_NEON)
static LEAN_INLINE float32x4_t Load3(const float* p) {
    const float32x2_t lo = vld1_f32(p);
    const float32x2_t hi = vld1_lane_f32(p + 2, vdup_n_f32(0.0f), 0);
    return vcombine_f32(lo, hi);
}
static LEAN_INLINE void Store3(float* p, float32x4_t v) {
    vst1_f32(p, vget_low_f32(v));
    vst1q_lane_f32(p + 2, v, 2);
}
#endif

// ---------------------------------------------------------------------------------------------------- lane access
template <uint32_t R, uint32_t L> static LEAN_INLINE void Rd(float (&v)[4]) {
    v[0] = V(Ix(R, L, 0));
    if constexpr (L >= 2) v[1] = V(Ix(R, L, 1));
    if constexpr (L >= 3) v[2] = V(Ix(R, L, 2));
    if constexpr (L >= 4) v[3] = V(Ix(R, L, 3));
}

// source prefix P applied to the L lanes of v (AllegrexContext::apply_vfpu_source_prefix; lanes >= L read as 0)
template <uint32_t P, uint32_t L, uint32_t I> static LEAN_INLINE float PfxLane(const float (&o)[4]) {
    constexpr uint32_t sw = (P >> (I * 2u)) & 3u;
    constexpr bool ab = ((P >> (8u + I)) & 1u) != 0u;
    constexpr bool cs = ((P >> (12u + I)) & 1u) != 0u;
    constexpr bool ng = ((P >> (16u + I)) & 1u) != 0u;
    float out;
    if constexpr (cs) {
        out = kPfxConst[sw + (ab ? 4u : 0u)];
    } else {
        if constexpr (sw < L) out = o[sw]; else out = 0.0f;
        if constexpr (ab) out = __builtin_fabsf(out);
    }
    if constexpr (ng) out = F(B(out) ^ 0x80000000u);
    return out;
}
template <uint32_t P, uint32_t L> static LEAN_INLINE void Spfx(float (&v)[4]) {
    if constexpr (P != 0xE4u) {
        const float o[4] = {v[0], v[1], v[2], v[3]};
        v[0] = PfxLane<P, L, 0>(o);
        if constexpr (L >= 2) v[1] = PfxLane<P, L, 1>(o);
        if constexpr (L >= 3) v[2] = PfxLane<P, L, 2>(o);
        if constexpr (L >= 4) v[3] = PfxLane<P, L, 3>(o);
    }
}

// destination prefix D: saturation, then the masked store (AllegrexContext::write_vfpu_vector_with_destination_prefix
// without the final reset of the prefixes, which Eat<> does)
template <uint32_t R, uint32_t L, uint32_t D, uint32_t I> static LEAN_INLINE void WrLane(float x) {
    if constexpr (((D >> (8u + I)) & 1u) == 0u) {
        constexpr uint32_t sat = (D >> (I * 2u)) & 3u;
        if constexpr (sat == 1u) x = fminf(1.0f, fmaxf(0.0f, x));
        else if constexpr (sat == 3u) x = fminf(1.0f, fmaxf(-1.0f, x));
        V(Ix(R, L, I)) = x;
    }
}
template <uint32_t R, uint32_t L, uint32_t D> static LEAN_INLINE void Wr(const float (&v)[4]) {
    WrLane<R, L, D, 0>(v[0]);
    if constexpr (L >= 2) WrLane<R, L, D, 1>(v[1]);
    if constexpr (L >= 3) WrLane<R, L, D, 2>(v[2]);
    if constexpr (L >= 4) WrLane<R, L, D, 3>(v[3]);
}

// the prefix registers go back to their defaults after an instruction that consumed them
template <uint32_t S, uint32_t T, uint32_t D> static LEAN_INLINE void Eat() {
    if constexpr (S != kS0) g_cpu.vfpu_ctrl[0] = kS0;
    if constexpr (T != kT0) g_cpu.vfpu_ctrl[1] = kT0;
    if constexpr (D != kD0) g_cpu.vfpu_ctrl[2] = kD0;
}

// ---------------------------------------------------------------------------------------------------- prefix setters
template <uint32_t W> static LEAN_INLINE void vpfx() {
    constexpr uint32_t control = (W >> 24u) & 3u;
    constexpr uint32_t data = control == 2u ? (W & 0x000FFFFFu) & 0x00000FFFu : (W & 0x000FFFFFu);
    g_cpu.vfpu_ctrl[control] = data;
}

// ---------------------------------------------------------------------------------------------------- memory forms
constexpr uint32_t ScalarOfMem(uint32_t w) { return ((w >> 16u) & 0x1Fu) | ((w & 3u) << 5u); }
constexpr uint32_t VectorOfMem(uint32_t w) { return ((w >> 16u) & 0x1Fu) | ((w & 1u) << 5u); }

template <uint32_t W> static LEAN_INLINE void lvs(uint32_t a) {
    V(AllegrexContext::vfpu_scalar_index(ScalarOfMem(W))) = F(lean_lw(a));
}
template <uint32_t W> static LEAN_INLINE void svs(uint32_t a) {
    lean_sw(a, B(V(AllegrexContext::vfpu_scalar_index(ScalarOfMem(W)))));
}
template <uint32_t W> static LEAN_INLINE void lvs_p(const uint8_t* p) {
    V(AllegrexContext::vfpu_scalar_index(ScalarOfMem(W))) = F(lean_lw_p(p));
}
template <uint32_t W> static LEAN_INLINE void svs_p(uint8_t* p) {
    lean_sw_p(p, B(V(AllegrexContext::vfpu_scalar_index(ScalarOfMem(W)))));
}
template <uint32_t W> static LEAN_INLINE void lvq(uint32_t a) {
    constexpr uint32_t R = VectorOfMem(W);
#if LEAN_HAVE_NEON
    if constexpr (Contig4(R)) {
        vst1q_f32(&V(Ix(R, 4, 0)), vreinterpretq_f32_u8(vld1q_u8(lean_h(a))));
        return;
    }
#endif
    const uint32_t x0 = lean_lw(a), x1 = lean_lw(a + 4u), x2 = lean_lw(a + 8u), x3 = lean_lw(a + 12u);
    V(Ix(R, 4, 0)) = F(x0); V(Ix(R, 4, 1)) = F(x1); V(Ix(R, 4, 2)) = F(x2); V(Ix(R, 4, 3)) = F(x3);
}
template <uint32_t W> static LEAN_INLINE void svq(uint32_t a) {
    constexpr uint32_t R = VectorOfMem(W);
#if LEAN_HAVE_NEON
    if constexpr (Contig4(R)) {
        vst1q_u8(lean_h(a), vreinterpretq_u8_f32(vld1q_f32(&V(Ix(R, 4, 0)))));
        return;
    }
#endif
    const uint32_t x0 = B(V(Ix(R, 4, 0))), x1 = B(V(Ix(R, 4, 1))), x2 = B(V(Ix(R, 4, 2))), x3 = B(V(Ix(R, 4, 3)));
    lean_sw(a, x0); lean_sw(a + 4u, x1); lean_sw(a + 8u, x2); lean_sw(a + 12u, x3);
}
template <uint32_t W> static LEAN_INLINE void lvq_p(const uint8_t* p) {
    constexpr uint32_t R = VectorOfMem(W);
#if LEAN_HAVE_NEON
    if constexpr (Contig4(R)) {
        vst1q_f32(&V(Ix(R, 4, 0)), vreinterpretq_f32_u8(vld1q_u8(p)));
        return;
    }
#endif
    const uint32_t x0 = lean_lw_p(p), x1 = lean_lw_p(p + 4u), x2 = lean_lw_p(p + 8u), x3 = lean_lw_p(p + 12u);
    V(Ix(R, 4, 0)) = F(x0); V(Ix(R, 4, 1)) = F(x1); V(Ix(R, 4, 2)) = F(x2); V(Ix(R, 4, 3)) = F(x3);
}
template <uint32_t W> static LEAN_INLINE void svq_p(uint8_t* p) {
    constexpr uint32_t R = VectorOfMem(W);
#if LEAN_HAVE_NEON
    if constexpr (Contig4(R)) {
        vst1q_u8(p, vreinterpretq_u8_f32(vld1q_f32(&V(Ix(R, 4, 0)))));
        return;
    }
#endif
    const uint32_t x0 = B(V(Ix(R, 4, 0))), x1 = B(V(Ix(R, 4, 1))), x2 = B(V(Ix(R, 4, 2))), x3 = B(V(Ix(R, 4, 3)));
    lean_sw_p(p, x0); lean_sw_p(p + 4u, x1); lean_sw_p(p + 8u, x2); lean_sw_p(p + 12u, x3);
}

// mtv / mfv: the scalar register number may name a control register (128..143)
template <uint32_t W> static LEAN_INLINE void mtv(uint32_t v) {
    constexpr uint32_t reg = W & 0xFFu;
    if constexpr (reg < 128u) V(AllegrexContext::vfpu_scalar_index(reg)) = F(v);
    else if constexpr (reg < 144u) g_cpu.vfpu_ctrl[reg - 128u] = v;
}
template <uint32_t W> static LEAN_INLINE uint32_t mfv() {
    constexpr uint32_t reg = W & 0xFFu;
    if constexpr (reg < 128u) return B(V(AllegrexContext::vfpu_scalar_index(reg)));
    else if constexpr (reg < 144u) return g_cpu.vfpu_ctrl[reg - 128u];
    else return 0u;
}

// ---------------------------------------------------------------------------------------------------- vadd / vsub / vmul / vdiv
template <uint32_t Op> static LEAN_INLINE float VecOp(float a, float b) {
    if constexpr (Op == 0u) return a + b;
    else if constexpr (Op == 1u) return a - b;
    else if constexpr (Op == 2u) return a * b;
    else return a / b;
}
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vvec3() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    constexpr uint32_t op = (W >> 26u) == 0x19u ? 2u : ((W >> 23u) & 7u);
    constexpr uint32_t o = op <= 2u ? op : 3u;
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && S == kS0 && T == kT0 && D == kD0 && o <= 2u && Contig4(vs) && Contig4(vt) && Contig4(vd)) {
        const float32x4_t a = vld1q_f32(&V(Ix(vs, 4, 0))), b = vld1q_f32(&V(Ix(vt, 4, 0)));
        vst1q_f32(&V(Ix(vd, 4, 0)), o == 0u ? vaddq_f32(a, b) : (o == 1u ? vsubq_f32(a, b) : vmulq_f32(a, b)));
        return;
    }
#if defined(__ARM_NEON)
    if constexpr (L == 3u && S == kS0 && T == kT0 && D == kD0 && o <= 2u && Contig3(vs) && Contig3(vt) && Contig3(vd)) {
        const float32x4_t a = Load3(&V(Ix(vs, 3, 0))), b = Load3(&V(Ix(vt, 3, 0)));
        Store3(&V(Ix(vd, 3, 0)), o == 0u ? vaddq_f32(a, b) : (o == 1u ? vsubq_f32(a, b) : vmulq_f32(a, b)));
        return;
    }
    if constexpr (L == 2u && S == kS0 && T == kT0 && D == kD0 && o <= 2u && Contig2(vs) && Contig2(vt) && Contig2(vd)) {
        const float32x2_t a = vld1_f32(&V(Ix(vs, 2, 0))), b = vld1_f32(&V(Ix(vt, 2, 0)));
        vst1_f32(&V(Ix(vd, 2, 0)), o == 0u ? vadd_f32(a, b) : (o == 1u ? vsub_f32(a, b) : vmul_f32(a, b)));
        return;
    }
#endif
#endif
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    Rd<vt, L>(t); Spfx<T, L>(t);
    r[0] = VecOp<o>(s[0], t[0]);
    if constexpr (L >= 2) r[1] = VecOp<o>(s[1], t[1]);
    if constexpr (L >= 3) r[2] = VecOp<o>(s[2], t[2]);
    if constexpr (L >= 4) r[3] = VecOp<o>(s[3], t[3]);
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vdot
// result = (((0 + s0 t0) + s1 t1) + s2 t2) + s3 t3 over a four-lane view (lanes >= L start as 0 before the prefixes)
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vdot() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    float r = 0.0f;
    if constexpr (S == kS0 && T == kT0) {
#if LEAN_HAVE_NEON
        if constexpr (L == 4u && Contig4(vs) && Contig4(vt)) {
            const float32x4_t p = vmulq_f32(vld1q_f32(&V(Ix(vs, 4, 0))), vld1q_f32(&V(Ix(vt, 4, 0))));
#if defined(__ARM_NEON) && defined(__arm__)
            float32x2_t s = vadd_f32(vget_low_f32(p), vget_high_f32(p));
            s = vpadd_f32(s, s);
            r = vget_lane_f32(s, 0);
#else
            r += vgetq_lane_f32(p, 0); r += vgetq_lane_f32(p, 1); r += vgetq_lane_f32(p, 2); r += vgetq_lane_f32(p, 3);
#endif
        } else
#if defined(__ARM_NEON)
        if constexpr (L == 3u && Contig3(vs) && Contig3(vt)) {
            const float32x4_t p = vmulq_f32(Load3(&V(Ix(vs, 3, 0))), Load3(&V(Ix(vt, 3, 0))));
#if defined(__arm__)
            float32x2_t s = vadd_f32(vget_low_f32(p), vget_high_f32(p));
            s = vpadd_f32(s, s);
            r = vget_lane_f32(s, 0);
#else
            r += vgetq_lane_f32(p, 0); r += vgetq_lane_f32(p, 1); r += vgetq_lane_f32(p, 2);
#endif
        } else if constexpr (L == 2u && Contig2(vs) && Contig2(vt)) {
            const float32x2_t p = vmul_f32(vld1_f32(&V(Ix(vs, 2, 0))), vld1_f32(&V(Ix(vt, 2, 0))));
#if defined(__arm__)
            const float32x2_t s = vpadd_f32(p, p);
            r = vget_lane_f32(s, 0);
#else
            r += vget_lane_f32(p, 0); r += vget_lane_f32(p, 1);
#endif
        } else
#endif
#endif
        {
            // lanes >= L are +0 on both sides, their products +0, and r (which starts at +0) is never -0: skipping them is exact
            float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            Rd<vs, L>(s); Rd<vt, L>(t);
            r += s[0] * t[0];
            if constexpr (L >= 2) r += s[1] * t[1];
            if constexpr (L >= 3) r += s[2] * t[2];
            if constexpr (L >= 4) r += s[3] * t[3];
        }
    } else {
        float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        Rd<vs, L>(s); Rd<vt, L>(t);
        Spfx<S, 4>(s); Spfx<T, 4>(t);
        r += s[0] * t[0]; r += s[1] * t[1]; r += s[2] * t[2]; r += s[3] * t[3];
    }
    const float res[4] = {r, 0.0f, 0.0f, 0.0f};
    Wr<vd, 1, D>(res);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vscl
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vscl() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    constexpr uint32_t Tm = T & ~0xFFu;                 // every output lane selects lane 0 of the scalar
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && S == kS0 && Tm == 0u && D == kD0 && Contig4(vs) && Contig4(vd)) {
        const float k = V(Ix(vt, 1, 0));
        vst1q_f32(&V(Ix(vd, 4, 0)), vmulq_n_f32(vld1q_f32(&V(Ix(vs, 4, 0))), k));
        if constexpr (DoEat) Eat<S, T, D>();             // T may carry a pending prefix whose swizzle selects lane 0 anyway
        return;
    }
#if defined(__ARM_NEON)
    if constexpr (L == 3u && S == kS0 && Tm == 0u && D == kD0 && Contig3(vs) && Contig3(vd)) {
        const float k = V(Ix(vt, 1, 0));
        Store3(&V(Ix(vd, 3, 0)), vmulq_n_f32(Load3(&V(Ix(vs, 3, 0))), k));
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
    if constexpr (L == 2u && S == kS0 && Tm == 0u && D == kD0 && Contig2(vs) && Contig2(vd)) {
        const float k = V(Ix(vt, 1, 0));
        vst1_f32(&V(Ix(vd, 2, 0)), vmul_n_f32(vld1_f32(&V(Ix(vs, 2, 0))), k));
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
#endif
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    float t[4] = {V(Ix(vt, 1, 0)), 0.0f, 0.0f, 0.0f};
    Spfx<Tm, L>(t);
    r[0] = s[0] * t[0];
    if constexpr (L >= 2) r[1] = s[1] * t[1];
    if constexpr (L >= 3) r[2] = s[2] * t[2];
    if constexpr (L >= 4) r[3] = s[3] * t[3];
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vfad / vavg
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vhoriz() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr bool avg = ((W >> 16u) & 31u) == 7u;
    float r = 0.0f;
    if constexpr (!avg && S == kS0 && T == kT0) {
        float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        Rd<vs, L>(s);
        r += s[0];
        if constexpr (L >= 2) r += s[1];
        if constexpr (L >= 3) r += s[2];
        if constexpr (L >= 4) r += s[3];
    } else {
        constexpr uint32_t avg_prefix[4] = {0x0000F000u, 0x0000F0FFu, 0x0000FF55u, 0x0000FFAAu};
        constexpr uint32_t Tm = !avg ? ((T & ~0x000000FFu) | 0x0000F055u) : ((T & ~0x00000FFFu) | avg_prefix[L - 1u]);
        float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, w[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        Rd<vs, L>(s); Spfx<S, 4>(s);
        Spfx<Tm, 4>(w);
        r += s[0] * w[0]; r += s[1] * w[1]; r += s[2] * w[2]; r += s[3] * w[3];
    }
    const float res[4] = {r, 0.0f, 0.0f, 0.0f};
    Wr<vd, 1, D>(res);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vscmp / vsge / vslt
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vcmp3() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    constexpr uint32_t op = (W >> 23u) & 7u;            // 5 vscmp, 6 vsge, 7 vslt
    static_assert(op >= 5u && op <= 7u, "vcmp3 needs vscmp / vsge / vslt");
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && S == kS0 && T == kT0 && D == kD0 && (op == 6u || op == 7u) && Contig4(vs) && Contig4(vt) && Contig4(vd)) {
        const float32x4_t a = vld1q_f32(&V(Ix(vs, 4, 0))), b = vld1q_f32(&V(Ix(vt, 4, 0)));
        const uint32x4_t mask = op == 6u ? vcgeq_f32(a, b) : vcltq_f32(a, b);
        vst1q_f32(&V(Ix(vd, 4, 0)), vreinterpretq_f32_u32(vandq_u32(mask, vdupq_n_u32(0x3F800000u))));
        return;
    }
#endif
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Rd<vt, L>(t);
    Spfx<S, L>(s); Spfx<T, L>(t);
    auto lane = [&](auto idx) {
        constexpr uint32_t i = decltype(idx)::value;
        constexpr uint32_t ssw = (S >> (i * 2u)) & 3u, tsw = (T >> (i * 2u)) & 3u;
        constexpr bool sc = ((S >> (12u + i)) & 1u) != 0u, tc = ((T >> (12u + i)) & 1u) != 0u;
        if constexpr ((!sc && ssw >= L) || (!tc && tsw >= L)) {
            r[i] = 0.0f;                                 // an invalid swizzle is wired to an exact +0
        } else if constexpr (op == 5u) {
            const float difference = s[i] - t[i];
            if (__builtin_isnan(difference)) {
                const uint32_t sb = B(s[i]), tb = B(t[i]);
                const int64_t sm = static_cast<int64_t>(sb & 0x7FFFFFFFu), tm = static_cast<int64_t>(tb & 0x7FFFFFFFu);
                const int64_t os = (sb & 0x80000000u) != 0u ? -sm : sm, ot = (tb & 0x80000000u) != 0u ? -tm : tm;
                r[i] = os > ot ? 1.0f : os < ot ? -1.0f : 0.0f;
            } else {
                r[i] = difference > 0.0f ? 1.0f : difference < 0.0f ? -1.0f : 0.0f;
            }
        } else if constexpr (op == 6u) {
            r[i] = (!__builtin_isnan(s[i]) && !__builtin_isnan(t[i]) && s[i] >= t[i]) ? 1.0f : 0.0f;
        } else {
            r[i] = (!__builtin_isnan(s[i]) && !__builtin_isnan(t[i]) && s[i] < t[i]) ? 1.0f : 0.0f;
        }
    };
    lane(std::integral_constant<uint32_t, 0>{});
    if constexpr (L >= 2) lane(std::integral_constant<uint32_t, 1>{});
    if constexpr (L >= 3) lane(std::integral_constant<uint32_t, 2>{});
    if constexpr (L >= 4) lane(std::integral_constant<uint32_t, 3>{});
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- unary group (vmov, vabs, vneg, vsat, vrcp, vrsq, ...)
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vunary() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr uint32_t op = (W >> 16u) & 31u;
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && S == kS0 && D == kD0 && (op <= 2u || op == 4u || op == 5u) && Contig4(vs) && Contig4(vd)) {
        const float32x4_t a = vld1q_f32(&V(Ix(vs, 4, 0)));
        float32x4_t out;
        if constexpr (op == 0u) out = a;
        else if constexpr (op == 1u) out = vabsq_f32(a);
        else if constexpr (op == 2u) out = vnegq_f32(a);
        else if constexpr (op == 4u) out = vminq_f32(vmaxq_f32(a, vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
        else out = vminq_f32(vmaxq_f32(a, vdupq_n_f32(-1.0f)), vdupq_n_f32(1.0f));
        vst1q_f32(&V(Ix(vd, 4, 0)), out);
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#if defined(__ARM_NEON)
    if constexpr (L == 3u && S == kS0 && D == kD0 && (op <= 2u || op == 4u || op == 5u) && Contig3(vs) && Contig3(vd)) {
        const float32x4_t a = Load3(&V(Ix(vs, 3, 0)));
        float32x4_t out;
        if constexpr (op == 0u) out = a;
        else if constexpr (op == 1u) out = vabsq_f32(a);
        else if constexpr (op == 2u) out = vnegq_f32(a);
        else if constexpr (op == 4u) out = vminq_f32(vmaxq_f32(a, vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
        else out = vminq_f32(vmaxq_f32(a, vdupq_n_f32(-1.0f)), vdupq_n_f32(1.0f));
        Store3(&V(Ix(vd, 3, 0)), out);
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
    if constexpr (L == 2u && S == kS0 && D == kD0 && (op <= 2u || op == 4u || op == 5u) && Contig2(vs) && Contig2(vd)) {
        const float32x2_t a = vld1_f32(&V(Ix(vs, 2, 0)));
        float32x2_t out;
        if constexpr (op == 0u) out = a;
        else if constexpr (op == 1u) out = vabs_f32(a);
        else if constexpr (op == 2u) out = vneg_f32(a);
        else if constexpr (op == 4u) out = vmin_f32(vmax_f32(a, vdup_n_f32(0.0f)), vdup_n_f32(1.0f));
        else out = vmin_f32(vmax_f32(a, vdup_n_f32(-1.0f)), vdup_n_f32(1.0f));
        vst1_f32(&V(Ix(vd, 2, 0)), out);
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
#endif
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    r[0] = lean_vf::unary_value(op, s[0]);
    if constexpr (L >= 2) r[1] = lean_vf::unary_value(op, s[1]);
    if constexpr (L >= 3) r[2] = lean_vf::unary_value(op, s[2]);
    if constexpr (L >= 4) r[3] = lean_vf::unary_value(op, s[3]);
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// vidt, vzero, vone
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vidt() {
    constexpr uint32_t L = Len(W), vd = Vd(W);
    float v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    v[vd & (L >= 3u ? 3u : 1u)] = 1.0f;
    Wr<vd, L, D>(v);
    if constexpr (DoEat) Eat<S, T, D>();
}
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vinit() {
    constexpr uint32_t L = Len(W), vd = Vd(W);
    constexpr float fill = ((W >> 16u) & 31u) == 7u ? 1.0f : 0.0f;
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && D == kD0 && Contig4(vd)) {
        vst1q_f32(&V(Ix(vd, 4, 0)), vdupq_n_f32(fill));
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
    const float v[4] = {fill, fill, fill, fill};
    Wr<vd, L, D>(v);
    if constexpr (DoEat) Eat<S, T, D>();
}

// viim.s
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void viim() {
    constexpr uint32_t vd = (W >> 16u) & 0x7Fu;
    const float v[4] = {static_cast<float>(static_cast<int16_t>(W & 0xFFFFu)), 0.0f, 0.0f, 0.0f};
    Wr<vd, 1, D>(v);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- float <-> integer
// vf2in / vf2iz / vf2iu / vf2id.  The rounding of the guest (round half even, trunc, ceil, floor) on a value already known to
// lie inside the int32 range: done with an int32 conversion and a correction instead of a libm call.
template <uint32_t Mode> static LEAN_INLINE int32_t F2iRound(double scaled) {
    if constexpr (Mode == 17u) {
        return static_cast<int32_t>(scaled);                                             // trunc
    } else if constexpr (Mode == 18u) {                                                  // ceil
        const int32_t i = static_cast<int32_t>(scaled);
        return static_cast<double>(i) < scaled ? i + 1 : i;
    } else if constexpr (Mode == 16u) {                                                  // round half to even
        const int32_t i = static_cast<int32_t>(scaled);                                  // toward zero
        const double frac = scaled - static_cast<double>(i);                             // exact, |frac| < 1, same sign as scaled
        if (frac > 0.5) return i + 1;
        if (frac < -0.5) return i - 1;
        if (frac == 0.5) return (i & 1) == 0 ? i : i + 1;
        if (frac == -0.5) return (i & 1) == 0 ? i : i - 1;
        return i;
    } else {                                                                             // floor
        const int32_t i = static_cast<int32_t>(scaled);
        return static_cast<double>(i) > scaled ? i - 1 : i;
    }
}
template <uint32_t Mode> static LEAN_INLINE uint32_t F2iLane(float x, float scale) {
    if (__builtin_isnan(x)) return 0x7FFFFFFFu;
    const double scaled = static_cast<double>(x * scale);
    if (scaled > 2147483647.0) return 0x7FFFFFFFu;
    if (scaled <= -2147483648.0) return 0x80000000u;
    return static_cast<uint32_t>(F2iRound<Mode>(scaled));
}
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vf2i() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr uint32_t sexp = (W >> 16u) & 31u, mode = (W >> 21u) & 31u;
    constexpr uint32_t m = mode == 16u ? 16u : mode == 17u ? 17u : mode == 18u ? 18u : 19u;
    constexpr float scale = static_cast<float>(1u << sexp);          // 2^sexp (sexp <= 31): exact
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && m == 17u && S == kS0 && D == kD0 && Contig4(vs) && Contig4(vd)) {
        const float32x4_t a = vld1q_f32(&V(Ix(vs, 4, 0)));
        const float32x4_t sc = sexp == 0u ? a : vmulq_n_f32(a, scale);
        const int32x4_t iv = vcvtq_s32_f32(sc);
        const uint32x4_t ok = vceqq_f32(a, a);
        const int32x4_t res = vbslq_s32(ok, iv, vdupq_n_s32(0x7FFFFFFF));
        vst1q_f32(&V(Ix(vd, 4, 0)), vreinterpretq_f32_s32(res));
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    uint32_t r[4] = {0u, 0u, 0u, 0u};
    r[0] = F2iLane<m>(s[0], scale);
    if constexpr (L >= 2) r[1] = F2iLane<m>(s[1], scale);
    if constexpr (L >= 3) r[2] = F2iLane<m>(s[2], scale);
    if constexpr (L >= 4) r[3] = F2iLane<m>(s[3], scale);
    // only the write mask applies here (no saturation)
    if constexpr (((D >> 8u) & 1u) == 0u) V(Ix(vd, L, 0)) = F(r[0]);
    if constexpr (L >= 2 && ((D >> 9u) & 1u) == 0u) V(Ix(vd, L, 1)) = F(r[1]);
    if constexpr (L >= 3 && ((D >> 10u) & 1u) == 0u) V(Ix(vd, L, 2)) = F(r[2]);
    if constexpr (L >= 4 && ((D >> 11u) & 1u) == 0u) V(Ix(vd, L, 3)) = F(r[3]);
    if constexpr (DoEat) Eat<S, T, D>();
}
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vi2f() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr uint32_t sh = (W >> 16u) & 31u;
    constexpr float scale = 1.0f / static_cast<float>(1u << sh);     // 2^-sh: exact
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && S == kS0 && D == kD0 && Contig4(vs) && Contig4(vd)) {
        const int32x4_t iv = vreinterpretq_s32_f32(vld1q_f32(&V(Ix(vs, 4, 0))));
        float32x4_t fv = vcvtq_f32_s32(iv);
        if constexpr (sh != 0u) fv = vmulq_n_f32(fv, scale);
        vst1q_f32(&V(Ix(vd, 4, 0)), fv);
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    r[0] = static_cast<float>(static_cast<int32_t>(B(s[0]))) * scale;
    if constexpr (L >= 2) r[1] = static_cast<float>(static_cast<int32_t>(B(s[1]))) * scale;
    if constexpr (L >= 3) r[2] = static_cast<float>(static_cast<int32_t>(B(s[2]))) * scale;
    if constexpr (L >= 4) r[3] = static_cast<float>(static_cast<int32_t>(B(s[3]))) * scale;
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}
// vi2uc (Vi2x with sub-op 28): four signed integers -> one word of four bytes
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vi2uc() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    uint32_t packed = 0u;
    auto lane = [&](uint32_t i) {
        const int32_t value = static_cast<int32_t>(B(s[i]));
        const uint32_t byte = value < 0 ? 0u : (static_cast<uint32_t>(value) >> 23u) & 0xFFu;
        packed |= byte << (i * 8u);
    };
    lane(0);
    if constexpr (L >= 2) lane(1);
    if constexpr (L >= 3) lane(2);
    if constexpr (L >= 4) lane(3);
    const float res[4] = {F(packed), 0.0f, 0.0f, 0.0f};
    Wr<vd, 1, D>(res);
    if constexpr (DoEat) Eat<S, T, D>();
}
// vi2c (Extra): the top byte of each integer
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vi2c() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    uint32_t packed = (B(s[0]) >> 24u);
    if constexpr (L >= 2) packed |= (B(s[1]) >> 24u) << 8u;
    if constexpr (L >= 3) packed |= (B(s[2]) >> 24u) << 16u;
    if constexpr (L >= 4) packed |= (B(s[3]) >> 24u) << 24u;
    const float res[4] = {F(packed), 0.0f, 0.0f, 0.0f};
    Wr<vd, 1, D>(res);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- matrices
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vmmul() {
    constexpr uint32_t side = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
#if LEAN_HAVE_NEON
    if constexpr (side == 4u && (ContigM4(vs) || ContigM4T(vs)) && (ContigM4(vt) || ContigM4T(vt)) &&
                  (ContigM4(vd) || ContigM4T(vd))) {
        const float32x4_t zero = vdupq_n_f32(0.0f);
        float32x4_t out[4];
        if constexpr (ContigM4(vd)) {
            // result column a = sum over c (in order, starting from +0) of source column-vector c * target[a][c]
            // Unrolled and interleaved across all 4 columns using vmulq_lane_f32 (no NEON->VFP stall, hides vadd latency).
            float32x4_t sv0, sv1, sv2, sv3;
            if constexpr (ContigM4T(vs)) {
                sv0 = vld1q_f32(&V(MIx(vs, 4, 0, 0))); sv1 = vld1q_f32(&V(MIx(vs, 4, 0, 1)));
                sv2 = vld1q_f32(&V(MIx(vs, 4, 0, 2))); sv3 = vld1q_f32(&V(MIx(vs, 4, 0, 3)));
            } else {
                const float32x4x4_t sm = vld4q_f32(&V(MIx(vs, 4, 0, 0)));
                sv0 = sm.val[0]; sv1 = sm.val[1]; sv2 = sm.val[2]; sv3 = sm.val[3];
            }
            float32x4_t tv0, tv1, tv2, tv3;
            if constexpr (ContigM4(vt)) {
                tv0 = vld1q_f32(&V(MIx(vt, 4, 0, 0))); tv1 = vld1q_f32(&V(MIx(vt, 4, 1, 0)));
                tv2 = vld1q_f32(&V(MIx(vt, 4, 2, 0))); tv3 = vld1q_f32(&V(MIx(vt, 4, 3, 0)));
            } else {
                const float32x4x4_t tm = vld4q_f32(&V(MIx(vt, 4, 0, 0)));
                tv0 = tm.val[0]; tv1 = tm.val[1]; tv2 = tm.val[2]; tv3 = tm.val[3];
            }
            const float32x2_t lo0 = vget_low_f32(tv0), lo1 = vget_low_f32(tv1), lo2 = vget_low_f32(tv2), lo3 = vget_low_f32(tv3);
            const float32x2_t hi0 = vget_high_f32(tv0), hi1 = vget_high_f32(tv1), hi2 = vget_high_f32(tv2), hi3 = vget_high_f32(tv3);
            float32x4_t a0 = vaddq_f32(zero, vmulq_lane_f32(sv0, lo0, 0));
            float32x4_t a1 = vaddq_f32(zero, vmulq_lane_f32(sv0, lo1, 0));
            float32x4_t a2 = vaddq_f32(zero, vmulq_lane_f32(sv0, lo2, 0));
            float32x4_t a3 = vaddq_f32(zero, vmulq_lane_f32(sv0, lo3, 0));
            a0 = vaddq_f32(a0, vmulq_lane_f32(sv1, lo0, 1));
            a1 = vaddq_f32(a1, vmulq_lane_f32(sv1, lo1, 1));
            a2 = vaddq_f32(a2, vmulq_lane_f32(sv1, lo2, 1));
            a3 = vaddq_f32(a3, vmulq_lane_f32(sv1, lo3, 1));
            a0 = vaddq_f32(a0, vmulq_lane_f32(sv2, hi0, 0));
            a1 = vaddq_f32(a1, vmulq_lane_f32(sv2, hi1, 0));
            a2 = vaddq_f32(a2, vmulq_lane_f32(sv2, hi2, 0));
            a3 = vaddq_f32(a3, vmulq_lane_f32(sv2, hi3, 0));
            a0 = vaddq_f32(a0, vmulq_lane_f32(sv3, hi0, 1));
            a1 = vaddq_f32(a1, vmulq_lane_f32(sv3, hi1, 1));
            a2 = vaddq_f32(a2, vmulq_lane_f32(sv3, hi2, 1));
            a3 = vaddq_f32(a3, vmulq_lane_f32(sv3, hi3, 1));
            vst1q_f32(&V(MIx(vd, 4, 0, 0)), a0); vst1q_f32(&V(MIx(vd, 4, 1, 0)), a1);
            vst1q_f32(&V(MIx(vd, 4, 2, 0)), a2); vst1q_f32(&V(MIx(vd, 4, 3, 0)), a3);
        } else {
            // ContigM4T(vd): result row b (contiguous across a=0..3 at MIx(vd,4,0,b)) = sum_c T_c * s[b][c]
            float32x4_t tv0, tv1, tv2, tv3;
            if constexpr (ContigM4T(vt)) {
                tv0 = vld1q_f32(&V(MIx(vt, 4, 0, 0))); tv1 = vld1q_f32(&V(MIx(vt, 4, 0, 1)));
                tv2 = vld1q_f32(&V(MIx(vt, 4, 0, 2))); tv3 = vld1q_f32(&V(MIx(vt, 4, 0, 3)));
            } else {
                const float32x4x4_t tm = vld4q_f32(&V(MIx(vt, 4, 0, 0)));
                tv0 = tm.val[0]; tv1 = tm.val[1]; tv2 = tm.val[2]; tv3 = tm.val[3];
            }
            float32x4_t sv0, sv1, sv2, sv3;
            if constexpr (ContigM4(vs)) {
                sv0 = vld1q_f32(&V(MIx(vs, 4, 0, 0))); sv1 = vld1q_f32(&V(MIx(vs, 4, 1, 0)));
                sv2 = vld1q_f32(&V(MIx(vs, 4, 2, 0))); sv3 = vld1q_f32(&V(MIx(vs, 4, 3, 0)));
            } else {
                const float32x4x4_t sm = vld4q_f32(&V(MIx(vs, 4, 0, 0)));
                sv0 = sm.val[0]; sv1 = sm.val[1]; sv2 = sm.val[2]; sv3 = sm.val[3];
            }
            const float32x2_t lo0 = vget_low_f32(sv0), lo1 = vget_low_f32(sv1), lo2 = vget_low_f32(sv2), lo3 = vget_low_f32(sv3);
            const float32x2_t hi0 = vget_high_f32(sv0), hi1 = vget_high_f32(sv1), hi2 = vget_high_f32(sv2), hi3 = vget_high_f32(sv3);
            float32x4_t b0 = vaddq_f32(zero, vmulq_lane_f32(tv0, lo0, 0));
            float32x4_t b1 = vaddq_f32(zero, vmulq_lane_f32(tv0, lo1, 0));
            float32x4_t b2 = vaddq_f32(zero, vmulq_lane_f32(tv0, lo2, 0));
            float32x4_t b3 = vaddq_f32(zero, vmulq_lane_f32(tv0, lo3, 0));
            b0 = vaddq_f32(b0, vmulq_lane_f32(tv1, lo0, 1));
            b1 = vaddq_f32(b1, vmulq_lane_f32(tv1, lo1, 1));
            b2 = vaddq_f32(b2, vmulq_lane_f32(tv1, lo2, 1));
            b3 = vaddq_f32(b3, vmulq_lane_f32(tv1, lo3, 1));
            b0 = vaddq_f32(b0, vmulq_lane_f32(tv2, hi0, 0));
            b1 = vaddq_f32(b1, vmulq_lane_f32(tv2, hi1, 0));
            b2 = vaddq_f32(b2, vmulq_lane_f32(tv2, hi2, 0));
            b3 = vaddq_f32(b3, vmulq_lane_f32(tv2, hi3, 0));
            b0 = vaddq_f32(b0, vmulq_lane_f32(tv3, hi0, 1));
            b1 = vaddq_f32(b1, vmulq_lane_f32(tv3, hi1, 1));
            b2 = vaddq_f32(b2, vmulq_lane_f32(tv3, hi2, 1));
            b3 = vaddq_f32(b3, vmulq_lane_f32(tv3, hi3, 1));
            vst1q_f32(&V(MIx(vd, 4, 0, 0)), b0); vst1q_f32(&V(MIx(vd, 4, 0, 1)), b1);
            vst1q_f32(&V(MIx(vd, 4, 0, 2)), b2); vst1q_f32(&V(MIx(vd, 4, 0, 3)), b3);
        }
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
    float s[16] = {}, t[16] = {}, r[16] = {};
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) { s[j * 4u + i] = V(MIx(vs, side, j, i)); t[j * 4u + i] = V(MIx(vt, side, j, i)); }
    for (uint32_t a = 0; a < side; ++a)
        for (uint32_t b = 0; b < side; ++b) {
            float sum = 0.0f;
            for (uint32_t c = 0; c < side; ++c) sum += s[b * 4u + c] * t[a * 4u + c];
            r[a * 4u + b] = sum;
        }
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) V(MIx(vd, side, j, i)) = r[j * 4u + i];
    if constexpr (DoEat) Eat<S, T, D>();
}

template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vtfm() {
    constexpr uint32_t side = ((W >> 23u) & 3u) + 1u, input_length = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    if constexpr (S == kS0 && T == kT0 && D == kD0) {
#if LEAN_HAVE_NEON
        if constexpr (side == 4u && (ContigM4(vs) || ContigM4T(vs)) && Contig4(vd)) {
            float32x4_t col[4];
            if constexpr (ContigM4T(vs)) {
                for (uint32_t c = 0; c < 4; ++c) col[c] = vld1q_f32(&V(MIx(vs, 4, 0, c)));
            } else {
                const float32x4x4_t cm = vld4q_f32(&V(MIx(vs, 4, 0, 0)));
                for (uint32_t c = 0; c < 4; ++c) col[c] = cm.val[c];
            }
            if constexpr (input_length == 4u && Contig4(vt)) {
                const float32x4_t tv = vld1q_f32(&V(Ix(vt, 4, 0)));
                const float32x2_t lo = vget_low_f32(tv), hi = vget_high_f32(tv);
                float32x4_t acc = vaddq_f32(vdupq_n_f32(0.0f), vmulq_lane_f32(col[0], lo, 0));
                acc = vaddq_f32(acc, vmulq_lane_f32(col[1], lo, 1));
                acc = vaddq_f32(acc, vmulq_lane_f32(col[2], hi, 0));
                acc = vaddq_f32(acc, vmulq_lane_f32(col[3], hi, 1));
                vst1q_f32(&V(Ix(vd, 4, 0)), acc);
                return;
            }
            const float t0 = input_length >= 1u ? V(Ix(vt, 4, 0)) : 0.0f;
            const float t1 = input_length >= 2u ? V(Ix(vt, 4, 1)) : 0.0f;
            const float t2 = input_length >= 3u ? V(Ix(vt, 4, 2)) : 0.0f;
            const float t3 = input_length >= 4u ? V(Ix(vt, 4, 3)) : 1.0f;
            float32x4_t acc = vaddq_f32(vdupq_n_f32(0.0f), vmulq_n_f32(col[0], t0));
            acc = vaddq_f32(acc, vmulq_n_f32(col[1], t1));
            acc = vaddq_f32(acc, vmulq_n_f32(col[2], t2));
            acc = vaddq_f32(acc, vmulq_n_f32(col[3], t3));
            vst1q_f32(&V(Ix(vd, 4, 0)), acc);
            return;
        }
#endif
        if constexpr (side == 3u) {
#if LEAN_HAVE_NEON
            if constexpr ((ContigM3(vs) && MIx(vs, 3, 0, 0) <= 112u) || (ContigM3T(vs) && MIx(vs, 3, 0, 2) <= 124u)) {
                float32x4_t col[3];
                if constexpr (ContigM3T(vs)) {
                    col[0] = vld1q_f32(&V(MIx(vs, 3, 0, 0)));
                    col[1] = vld1q_f32(&V(MIx(vs, 3, 0, 1)));
                    col[2] = vld1q_f32(&V(MIx(vs, 3, 0, 2)));
                } else {
                    const float32x4x4_t cm = vld4q_f32(&V(MIx(vs, 3, 0, 0)));
                    col[0] = cm.val[0]; col[1] = cm.val[1]; col[2] = cm.val[2];
                }
                float32x4_t acc;
                if constexpr (input_length == 3u && Contig3(vt) && Ix(vt, 3, 0) <= 124u) {
                    const float32x4_t tv = vld1q_f32(&V(Ix(vt, 3, 0)));
                    const float32x2_t lo = vget_low_f32(tv), hi = vget_high_f32(tv);
                    acc = vaddq_f32(vdupq_n_f32(0.0f), vmulq_lane_f32(col[0], lo, 0));
                    acc = vaddq_f32(acc, vmulq_lane_f32(col[1], lo, 1));
                    acc = vaddq_f32(acc, vmulq_lane_f32(col[2], hi, 0));
                } else {
                    const float t0 = input_length >= 1u ? V(Ix(vt, 3, 0)) : 0.0f;
                    const float t1 = input_length >= 2u ? V(Ix(vt, 3, 1)) : 0.0f;
                    const float t2 = input_length >= 3u ? V(Ix(vt, 3, 2)) : 1.0f;
                    acc = vaddq_f32(vdupq_n_f32(0.0f), vmulq_n_f32(col[0], t0));
                    acc = vaddq_f32(acc, vmulq_n_f32(col[1], t1));
                    acc = vaddq_f32(acc, vmulq_n_f32(col[2], t2));
                }
#if defined(__ARM_NEON)
                if constexpr (Contig3(vd)) {
                    vst1_f32(&V(Ix(vd, 3, 0)), vget_low_f32(acc));
                    vst1q_lane_f32(&V(Ix(vd, 3, 2)), acc, 2);
                    return;
                }
#endif
                V(Ix(vd, 3, 0)) = vgetq_lane_f32(acc, 0);
                V(Ix(vd, 3, 1)) = vgetq_lane_f32(acc, 1);
                V(Ix(vd, 3, 2)) = vgetq_lane_f32(acc, 2);
                return;
            }
#endif
            const float t0 = input_length >= 1u ? V(Ix(vt, 3, 0)) : 0.0f;
            const float t1 = input_length >= 2u ? V(Ix(vt, 3, 1)) : 0.0f;
            const float t2 = input_length >= 3u ? V(Ix(vt, 3, 2)) : 1.0f;
            float r0 = 0.0f; r0 += V(MIx(vs, 3, 0, 0)) * t0; r0 += V(MIx(vs, 3, 0, 1)) * t1; r0 += V(MIx(vs, 3, 0, 2)) * t2;
            float r1 = 0.0f; r1 += V(MIx(vs, 3, 1, 0)) * t0; r1 += V(MIx(vs, 3, 1, 1)) * t1; r1 += V(MIx(vs, 3, 1, 2)) * t2;
            float r2 = 0.0f; r2 += V(MIx(vs, 3, 2, 0)) * t0; r2 += V(MIx(vs, 3, 2, 1)) * t1; r2 += V(MIx(vs, 3, 2, 2)) * t2;
            V(Ix(vd, 3, 0)) = r0; V(Ix(vd, 3, 1)) = r1; V(Ix(vd, 3, 2)) = r2;
            return;
        } else if constexpr (side == 2u) {
            const float t0 = input_length >= 1u ? V(Ix(vt, 2, 0)) : 0.0f;
            const float t1 = input_length >= 2u ? V(Ix(vt, 2, 1)) : 1.0f;
            float r0 = 0.0f; r0 += V(MIx(vs, 2, 0, 0)) * t0; r0 += V(MIx(vs, 2, 0, 1)) * t1;
            float r1 = 0.0f; r1 += V(MIx(vs, 2, 1, 0)) * t0; r1 += V(MIx(vs, 2, 1, 1)) * t1;
            V(Ix(vd, 2, 0)) = r0; V(Ix(vd, 2, 1)) = r1;
            return;
        }
    }
    float matrix[16] = {}, target_raw[4] = {0.0f, 0.0f, 0.0f, 0.0f}, target[4] = {0.0f, 0.0f, 0.0f, 0.0f}, result[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) matrix[j * 4u + i] = V(MIx(vs, side, j, i));
    for (uint32_t lane = 0; lane < side; ++lane) target_raw[lane] = V(Ix(vt, side, lane));
    for (uint32_t lane = 0; lane < 4u; ++lane) target[lane] = lane < input_length ? target_raw[lane] : 0.0f;
    if (side - 1u >= input_length) target[side - 1u] = 1.0f;
    for (uint32_t row = 0; row + 1u < side; ++row) {
        float sum = 0.0f;
        for (uint32_t column = 0; column < side; ++column) sum += matrix[row * 4u + column] * target[column];
        result[row] = sum;
    }
    float final_row[4] = {matrix[(side - 1u) * 4u + 0u], matrix[(side - 1u) * 4u + 1u], matrix[(side - 1u) * 4u + 2u], matrix[(side - 1u) * 4u + 3u]};
    Spfx<S, 4>(final_row);
    Spfx<T, 4>(target);
    for (uint32_t column = 0; column < 4u; ++column) result[side - 1u] += final_row[column] * target[column];
    constexpr uint32_t last_lane = side - 1u;
    constexpr uint32_t Dm = ((D & (1u << 8u)) << last_lane) | ((D & 3u) << (last_lane * 2u));
    Wr<vd, side, Dm>(result);
    if constexpr (DoEat) Eat<S, T, D>();
}

template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vmscl() {
    constexpr uint32_t side = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    if constexpr (S == kS0 && (T & ~0xFFu) == 0u && D == kD0) {
#if LEAN_HAVE_NEON
        if constexpr (side == 4u && ((ContigM4(vs) && ContigM4(vd)) || (ContigM4T(vs) && ContigM4T(vd)))) {
            const float k = V(Ix(vt, 1, 0));
            const uint32_t sb = MIx(vs, 4, 0, 0), db = MIx(vd, 4, 0, 0);
            const float32x4_t q0 = vld1q_f32(&V(sb + 0u)), q1 = vld1q_f32(&V(sb + 4u));
            const float32x4_t q2 = vld1q_f32(&V(sb + 8u)), q3 = vld1q_f32(&V(sb + 12u));
            vst1q_f32(&V(db + 0u), vmulq_n_f32(q0, k));
            vst1q_f32(&V(db + 4u), vmulq_n_f32(q1, k));
            vst1q_f32(&V(db + 8u), vmulq_n_f32(q2, k));
            vst1q_f32(&V(db + 12u), vmulq_n_f32(q3, k));
            if constexpr (DoEat) Eat<S, T, D>();
            return;
        }
#endif
        const float k = V(Ix(vt, 1, 0));
        float r[16];
        for (uint32_t j = 0; j < side; ++j)
            for (uint32_t i = 0; i < side; ++i) r[j * 4u + i] = V(MIx(vs, side, j, i)) * k;
        for (uint32_t j = 0; j < side; ++j)
            for (uint32_t i = 0; i < side; ++i) V(MIx(vd, side, j, i)) = r[j * 4u + i];
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
    float source[16] = {}, target[4] = {0.0f, 0.0f, 0.0f, 0.0f}, result[16] = {}, previous[16] = {};
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) { source[j * 4u + i] = V(MIx(vs, side, j, i)); previous[j * 4u + i] = V(MIx(vd, side, j, i)); }
    target[0] = V(Ix(vt, 1, 0));
    const float scalar = target[0];
    for (uint32_t row = 0; row + 1u < side; ++row)
        for (uint32_t column = 0; column < side; ++column) result[row * 4u + column] = source[row * 4u + column] * scalar;
    constexpr uint32_t last_row = side - 1u;
    float final_row[4] = {source[last_row * 4u + 0u], source[last_row * 4u + 1u], source[last_row * 4u + 2u], source[last_row * 4u + 3u]};
    Spfx<S, 4>(final_row);
    constexpr uint32_t target_lane = (vt >> 5u) & 3u;
    target[target_lane] = scalar;
    constexpr uint32_t Tm = (T & ~0xFFu) | (target_lane * 0x55u);
    Spfx<Tm, 4>(target);
    for (uint32_t column = 0; column < side; ++column) {
        float value = final_row[column] * target[column];
        if (((D >> (8u + column)) & 1u) != 0u) value = previous[last_row * 4u + column];
        else {
            const uint32_t saturation = (D >> (column * 2u)) & 3u;
            if (saturation == 1u) value = fminf(1.0f, fmaxf(0.0f, value));
            else if (saturation == 3u) value = fminf(1.0f, fmaxf(-1.0f, value));
        }
        result[last_row * 4u + column] = value;
    }
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) V(MIx(vd, side, j, i)) = result[j * 4u + i];
    if constexpr (DoEat) Eat<S, T, D>();
}

// vcst
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vcst() {
    static constexpr uint32_t kCstBits[32] = {
        0x00000000u, 0x7F7FFFFFu, 0x3FB504F3u, 0x3F3504F3u, 0x3F906EBAu, 0x3F22F983u, 0x3EA2F983u, 0x3F490FDBu,
        0x3FC90FDBu, 0x40490FDBu, 0x402DF854u, 0x3FB8AA3Bu, 0x3EDE5BD9u, 0x3F317218u, 0x40135D8Eu, 0x40C90FDBu,
        0x3F060A92u, 0x3E9A209Bu, 0x40549A78u, 0x3F5DB3D7u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
    };
    constexpr uint32_t L = Len(W), vd = Vd(W);
    constexpr float c = __builtin_bit_cast(float, kCstBits[(W >> 16u) & 31u]);
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && D == kD0 && Contig4(vd)) {
        vst1q_f32(&V(Ix(vd, 4, 0)), vdupq_n_f32(c));
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
#endif
    const float v[4] = {c, c, c, c};
    Wr<vd, L, D>(v);
    if constexpr (DoEat) Eat<S, T, D>();
}

// vocp (1 - s)
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vocp() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
#if LEAN_HAVE_NEON
    if constexpr (L == 4u && S == kS0 && T == kT0 && D == kD0 && Contig4(vs) && Contig4(vd)) {
        const float32x4_t a = vld1q_f32(&V(Ix(vs, 4, 0)));
        vst1q_f32(&V(Ix(vd, 4, 0)), vsubq_f32(vdupq_n_f32(1.0f), a));
        return;
    }
#endif
    if constexpr (S == kS0 && T == kT0 && D == kD0) {
        float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        Rd<vs, L>(s);
        V(Ix(vd, L, 0)) = __builtin_isnan(s[0]) ? __builtin_fabsf(s[0]) : 1.0f - s[0];
        if constexpr (L >= 2) V(Ix(vd, L, 1)) = __builtin_isnan(s[1]) ? __builtin_fabsf(s[1]) : 1.0f - s[1];
        if constexpr (L >= 3) V(Ix(vd, L, 2)) = __builtin_isnan(s[2]) ? __builtin_fabsf(s[2]) : 1.0f - s[2];
        if constexpr (L >= 4) V(Ix(vd, L, 3)) = __builtin_isnan(s[3]) ? __builtin_fabsf(s[3]) : 1.0f - s[3];
        return;
    }
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s);
    Spfx<S | 0x000F0000u, L>(s);
    Spfx<(T & ~0x000000FFu) | 0x0000F055u, L>(t);
    auto lane = [&](auto idx) {
        constexpr uint32_t i = decltype(idx)::value;
        constexpr uint32_t ssw = (S >> (i * 2u)) & 3u, tsw = (T >> (i * 2u)) & 3u;
        constexpr bool sc = ((S >> (12u + i)) & 1u) != 0u, tc = ((T >> (12u + i)) & 1u) != 0u;
        if constexpr ((!sc && ssw >= L) || (!tc && tsw >= L)) {
            r[i] = 0.0f;
        } else {
            r[i] = __builtin_isnan(s[i]) ? __builtin_fabsf(s[i]) : t[i] + s[i];
        }
    };
    lane(std::integral_constant<uint32_t, 0>{});
    if constexpr (L >= 2) lane(std::integral_constant<uint32_t, 1>{});
    if constexpr (L >= 3) lane(std::integral_constant<uint32_t, 2>{});
    if constexpr (L >= 4) lane(std::integral_constant<uint32_t, 3>{});
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// vcrs.t
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vcrs() {
    constexpr uint32_t vd = Vd(W), vs = Vs(W), vt = Vt(W);
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, 3>(s); Spfx<S, 3>(s);
    Rd<vt, 3>(t); Spfx<T, 3>(t);
    const float r[4] = {s[1] * t[2], s[2] * t[0], s[0] * t[1], 0.0f};
    Wr<vd, 3, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// vmidt
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vmidt() {
    constexpr uint32_t side = Len(W), vd = Vd(W);
    if constexpr ((S & ~0xFFu) == 0u && (D & 0xF00u) == 0u) {
#if LEAN_HAVE_NEON
        if constexpr (side == 4u && (ContigM4(vd) || ContigM4T(vd))) {
            static constexpr float kId[4][4] = {
                {1.0f, 0.0f, 0.0f, 0.0f},
                {0.0f, 1.0f, 0.0f, 0.0f},
                {0.0f, 0.0f, 1.0f, 0.0f},
                {0.0f, 0.0f, 0.0f, 1.0f},
            };
            const uint32_t db = MIx(vd, 4, 0, 0);
            vst1q_f32(&V(db + 0u), vld1q_f32(kId[0]));
            vst1q_f32(&V(db + 4u), vld1q_f32(kId[1]));
            vst1q_f32(&V(db + 8u), vld1q_f32(kId[2]));
            vst1q_f32(&V(db + 12u), vld1q_f32(kId[3]));
            if constexpr (DoEat) Eat<S, T, D>();
            return;
        }
#endif
        for (uint32_t row = 0u; row < side; ++row)
            for (uint32_t col = 0u; col < side; ++col)
                V(MIx(vd, side, row, col)) = (row == col) ? 1.0f : 0.0f;
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
    float mat[16] = {};
    for (uint32_t row = 0u; row < side; ++row)
        for (uint32_t col = 0u; col < side; ++col)
            mat[row * 4u + col] = (row == col) ? 1.0f : 0.0f;
    constexpr uint32_t last_row = side - 1u;
    constexpr uint32_t Sm = (S & ~0xFFu) | 0xF000u |
        ((last_row == 0u ? 1u : 0u) << 0u) | ((last_row == 1u ? 1u : 0u) << 2u) |
        ((last_row == 2u ? 1u : 0u) << 4u) | ((last_row == 3u ? 1u : 0u) << 6u);
    float frow[4] = {mat[last_row * 4u + 0u], mat[last_row * 4u + 1u], mat[last_row * 4u + 2u], mat[last_row * 4u + 3u]};
    Spfx<Sm, 4>(frow);
    for (uint32_t col = 0u; col < side; ++col) {
        if (((D >> (8u + col)) & 1u) == 0u) mat[last_row * 4u + col] = frow[col];
        else mat[last_row * 4u + col] = V(MIx(vd, side, last_row, col));
    }
    for (uint32_t row = 0u; row < side; ++row)
        for (uint32_t col = 0u; col < side; ++col)
            V(MIx(vd, side, row, col)) = mat[row * 4u + col];
    if constexpr (DoEat) Eat<S, T, D>();
}

// vmmov
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vmmov() {
    constexpr uint32_t side = Len(W), vd = Vd(W), vs = Vs(W);
    if constexpr (S == kS0 && D == kD0) {
#if LEAN_HAVE_NEON
        if constexpr (side == 4u && ((ContigM4(vs) && ContigM4(vd)) || (ContigM4T(vs) && ContigM4T(vd)))) {
            const uint32_t sb = MIx(vs, 4, 0, 0), db = MIx(vd, 4, 0, 0);
            const float32x4_t q0 = vld1q_f32(&V(sb + 0u)), q1 = vld1q_f32(&V(sb + 4u));
            const float32x4_t q2 = vld1q_f32(&V(sb + 8u)), q3 = vld1q_f32(&V(sb + 12u));
            vst1q_f32(&V(db + 0u), q0); vst1q_f32(&V(db + 4u), q1);
            vst1q_f32(&V(db + 8u), q2); vst1q_f32(&V(db + 12u), q3);
            if constexpr (DoEat) Eat<S, T, D>();
            return;
        }
#endif
        float r[16];
        for (uint32_t j = 0; j < side; ++j)
            for (uint32_t i = 0; i < side; ++i) r[j * 4u + i] = V(MIx(vs, side, j, i));
        for (uint32_t j = 0; j < side; ++j)
            for (uint32_t i = 0; i < side; ++i) V(MIx(vd, side, j, i)) = r[j * 4u + i];
        if constexpr (DoEat) Eat<S, T, D>();
        return;
    }
    float source[16] = {}, prev[16] = {};
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) { source[j * 4u + i] = V(MIx(vs, side, j, i)); prev[j * 4u + i] = V(MIx(vd, side, j, i)); }
    constexpr uint32_t last_row = side - 1u;
    float frow[4] = {source[last_row * 4u + 0u], source[last_row * 4u + 1u], source[last_row * 4u + 2u], source[last_row * 4u + 3u]};
    Spfx<S, 4>(frow);
    for (uint32_t col = 0u; col < side; ++col) {
        float value = frow[col];
        if (((D >> (8u + col)) & 1u) != 0u) value = prev[last_row * 4u + col];
        else {
            const uint32_t sat = (D >> (col * 2u)) & 3u;
            if (sat == 1u) value = fminf(1.0f, fmaxf(0.0f, value));
            else if (sat == 3u) value = fminf(1.0f, fmaxf(-1.0f, value));
        }
        source[last_row * 4u + col] = value;
    }
    for (uint32_t j = 0; j < side; ++j)
        for (uint32_t i = 0; i < side; ++i) V(MIx(vd, side, j, i)) = source[j * 4u + i];
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vminmax (vmin / vmax)
template <bool Maximum> static LEAN_INLINE float MinMaxLane(float s, float t) {
    const uint32_t sb = B(s), tb = B(t);
    if (((sb & 0x7F800000u) == 0x7F800000u) || ((tb & 0x7F800000u) == 0x7F800000u)) {
        const int32_t ss = static_cast<int32_t>(sb);
        const int32_t ts = static_cast<int32_t>(tb);
        const bool both_neg = ss < 0 && ts < 0;
        const int32_t sel = Maximum
            ? (both_neg ? (ts < ss ? ts : ss) : (ts > ss ? ts : ss))
            : (both_neg ? (ts > ss ? ts : ss) : (ts < ss ? ts : ss));
        return F(static_cast<uint32_t>(sel));
    }
    if constexpr (Maximum) return t < s ? s : t;
    else return s < t ? s : t;
}
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vminmax() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W), vt = Vt(W);
    constexpr bool maximum = ((W >> 23u) & 7u) == 3u;
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    Rd<vt, L>(t); Spfx<T, L>(t);
    auto lane = [&](auto idx) {
        constexpr uint32_t i = decltype(idx)::value;
        constexpr uint32_t ssw = (S >> (i * 2u)) & 3u, tsw = (T >> (i * 2u)) & 3u;
        constexpr bool sc = ((S >> (12u + i)) & 1u) != 0u, tc = ((T >> (12u + i)) & 1u) != 0u;
        if constexpr ((!sc && ssw >= L) || (!tc && tsw >= L)) {
            r[i] = 0.0f;
        } else {
            r[i] = MinMaxLane<maximum>(s[i], t[i]);
        }
    };
    lane(std::integral_constant<uint32_t, 0>{});
    if constexpr (L >= 2) lane(std::integral_constant<uint32_t, 1>{});
    if constexpr (L >= 3) lane(std::integral_constant<uint32_t, 2>{});
    if constexpr (L >= 4) lane(std::integral_constant<uint32_t, 3>{});
    Wr<vd, L, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vx2i / vi2us / vi2s
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vx2i() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W), op = (W >> 16u) & 3u;
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    uint32_t bits_out[4] = {0u, 0u, 0u, 0u};
    constexpr uint32_t DL = (op <= 1u) ? 4u : ((L == 1u) ? 2u : 4u);
    if constexpr (op == 0u) {
        uint32_t val = B(s[0]);
        for (uint32_t lane = 0u; lane < 4u; ++lane) {
            bits_out[lane] = ((val & 0xFFu) * 0x01010101u) >> 1u;
            val >>= 8u;
        }
    } else if constexpr (op == 1u) {
        const uint32_t val = B(s[0]);
        bits_out[0] = (val & 0x000000FFu) << 24u;
        bits_out[1] = (val & 0x0000FF00u) << 16u;
        bits_out[2] = (val & 0x00FF0000u) << 8u;
        bits_out[3] = val & 0xFF000000u;
    } else {
        constexpr uint32_t input_count = L < 2u ? L : 2u;
        for (uint32_t lane = 0u; lane < input_count; ++lane) {
            const uint32_t val = B(s[lane]);
            if constexpr (op == 2u) {
                bits_out[lane * 2u] = (val & 0x0000FFFFu) << 15u;
                bits_out[lane * 2u + 1u] = (val & 0xFFFF0000u) >> 1u;
            } else {
                bits_out[lane * 2u] = (val & 0x0000FFFFu) << 16u;
                bits_out[lane * 2u + 1u] = val & 0xFFFF0000u;
            }
        }
    }
    for (uint32_t lane = 0u; lane < DL; ++lane) r[lane] = F(bits_out[lane]);
    Wr<vd, DL, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vi2us() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr uint32_t DL = (L + 1u) / 2u;
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    for (uint32_t lane = 0u; lane < DL; ++lane) {
        const int32_t lo_s = static_cast<int32_t>(B(s[lane * 2u]));
        const uint32_t lo = lo_s > 0 ? (static_cast<uint32_t>(lo_s) >> 15u) : 0u;
        const int32_t hi_s = (lane * 2u + 1u < L) ? static_cast<int32_t>(B(s[lane * 2u + 1u])) : 0;
        const uint32_t hi = hi_s > 0 ? (static_cast<uint32_t>(hi_s) >> 15u) : 0u;
        r[lane] = F(lo | (hi << 16u));
    }
    Wr<vd, DL, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vi2s() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr uint32_t DL = (L + 1u) / 2u;
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    for (uint32_t lane = 0u; lane < DL; ++lane) {
        const uint32_t low = B(s[lane * 2u]) >> 16u;
        const uint32_t high = (lane * 2u + 1u < L) ? (B(s[lane * 2u + 1u]) & 0xFFFF0000u) : 0u;
        r[lane] = F(low | high);
    }
    Wr<vd, DL, D>(r);
    if constexpr (DoEat) Eat<S, T, D>();
}

// ---------------------------------------------------------------------------------------------------- vcmp / vcmov
template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vcmp() {
    constexpr uint32_t L = Len(W), vs = Vs(W), vt = Vt(W), cond = W & 15u;
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, t[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    Rd<vt, L>(t); Spfx<T, L>(t);
    auto cmp_lane = [](float sv, float tv) -> bool {
        if constexpr (cond == 0u) return false;
        else if constexpr (cond == 1u) return sv == tv;
        else if constexpr (cond == 2u) return sv < tv;
        else if constexpr (cond == 3u) return sv <= tv;
        else if constexpr (cond == 4u) return true;
        else if constexpr (cond == 5u) return sv != tv;
        else if constexpr (cond == 6u) return sv >= tv;
        else if constexpr (cond == 7u) return sv > tv;
        else if constexpr (cond == 8u) return sv == 0.0f;
        else if constexpr (cond == 9u) return __builtin_isnan(sv);
        else if constexpr (cond == 10u) return __builtin_isinf(sv);
        else if constexpr (cond == 11u) return __builtin_isnan(sv) || __builtin_isinf(sv);
        else if constexpr (cond == 12u) return sv != 0.0f;
        else if constexpr (cond == 13u) return !__builtin_isnan(sv);
        else if constexpr (cond == 14u) return !__builtin_isinf(sv);
        else return !(__builtin_isnan(sv) || __builtin_isinf(sv));
    };
    const bool r0 = cmp_lane(s[0], t[0]);
    const bool r1 = (L >= 2u) ? cmp_lane(s[1], t[1]) : false;
    const bool r2 = (L >= 3u) ? cmp_lane(s[2], t[2]) : false;
    const bool r3 = (L >= 4u) ? cmp_lane(s[3], t[3]) : false;
    uint32_t lane_bits = static_cast<uint32_t>(r0);
    if constexpr (L >= 2u) lane_bits |= static_cast<uint32_t>(r1) << 1u;
    if constexpr (L >= 3u) lane_bits |= static_cast<uint32_t>(r2) << 2u;
    if constexpr (L >= 4u) lane_bits |= static_cast<uint32_t>(r3) << 3u;
    bool any = r0, all = r0;
    if constexpr (L >= 2u) { any = any || r1; all = all && r1; }
    if constexpr (L >= 3u) { any = any || r2; all = all && r2; }
    if constexpr (L >= 4u) { any = any || r3; all = all && r3; }
    constexpr uint32_t affected = ((1u << L) - 1u) | (1u << 4u) | (1u << 5u);
    const uint32_t update = lane_bits | (static_cast<uint32_t>(any) << 4u) | (static_cast<uint32_t>(all) << 5u);
    g_cpu.vfpu_ctrl[3] = (g_cpu.vfpu_ctrl[3] & ~affected) | (update & affected);
    if constexpr (DoEat) Eat<S, T, D>();
}

template <uint32_t W, uint32_t S, uint32_t T, uint32_t D, bool DoEat = true> static LEAN_INLINE void vcmov() {
    constexpr uint32_t L = Len(W), vd = Vd(W), vs = Vs(W);
    constexpr uint32_t cond_idx = (W >> 16u) & 7u;
    constexpr bool move_if_false = ((W >> 19u) & 1u) != 0u;
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f}, d[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    Rd<vs, L>(s); Spfx<S, L>(s);
    Rd<vd, L>(d); Spfx<T, L>(d);
    const uint32_t cc = g_cpu.vfpu_ctrl[3];
    if constexpr (cond_idx < 6u) {
        const bool bit = ((cc >> cond_idx) & 1u) != 0u;
        if (bit == !move_if_false) {
            d[0] = s[0];
            if constexpr (L >= 2u) d[1] = s[1];
            if constexpr (L >= 3u) d[2] = s[2];
            if constexpr (L >= 4u) d[3] = s[3];
        }
    } else if constexpr (cond_idx == 6u) {
        constexpr bool want = !move_if_false;
        if ((((cc >> 0u) & 1u) != 0u) == want) d[0] = s[0];
        if constexpr (L >= 2u) if ((((cc >> 1u) & 1u) != 0u) == want) d[1] = s[1];
        if constexpr (L >= 3u) if ((((cc >> 2u) & 1u) != 0u) == want) d[2] = s[2];
        if constexpr (L >= 4u) if ((((cc >> 3u) & 1u) != 0u) == want) d[3] = s[3];
    }
    Wr<vd, L, D>(d);
    if constexpr (DoEat) Eat<S, T, D>();
}

} // namespace lean_vk
