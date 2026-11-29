// lean_neon_shim.h - the subset of <arm_neon.h> that the lean VFPU forms use, as plain C++ for the x86-64 test build
// (-DLEAN_NEON_SHIM).  Each intrinsic does what the ARM instruction does lane by lane in IEEE single precision with the
// default rounding; the ARM Advanced SIMD unit's flush-to-zero and default-NaN behaviour is not modelled (the guest-visible
// differences are denormal inputs / results and NaN payloads, see recomp/README.md).
#pragma once
#include <stdint.h>
#include <string.h>

struct float32x2_t { float v[2]; };
struct float32x4_t { float v[4]; };
struct int32x4_t { int32_t v[4]; };
struct uint32x4_t { uint32_t v[4]; };
struct uint8x16_t { uint8_t v[16]; };
struct float32x4x4_t { float32x4_t val[4]; };

static inline float32x4_t vld1q_f32(const float* p) { float32x4_t r; memcpy(r.v, p, 16); return r; }
static inline void vst1q_f32(float* p, float32x4_t a) { memcpy(p, a.v, 16); }
static inline uint8x16_t vld1q_u8(const uint8_t* p) { uint8x16_t r; memcpy(r.v, p, 16); return r; }
static inline void vst1q_u8(uint8_t* p, uint8x16_t a) { memcpy(p, a.v, 16); }
static inline float32x4_t vreinterpretq_f32_u8(uint8x16_t a) { float32x4_t r; memcpy(r.v, a.v, 16); return r; }
static inline uint8x16_t vreinterpretq_u8_f32(float32x4_t a) { uint8x16_t r; memcpy(r.v, a.v, 16); return r; }
static inline float32x4_t vreinterpretq_f32_u32(uint32x4_t a) { float32x4_t r; memcpy(r.v, a.v, 16); return r; }
static inline float32x4_t vreinterpretq_f32_s32(int32x4_t a) { float32x4_t r; memcpy(r.v, a.v, 16); return r; }
static inline int32x4_t vreinterpretq_s32_f32(float32x4_t a) { int32x4_t r; memcpy(r.v, a.v, 16); return r; }
static inline float32x2_t vget_low_f32(float32x4_t a) { float32x2_t r; r.v[0] = a.v[0]; r.v[1] = a.v[1]; return r; }
static inline float32x2_t vget_high_f32(float32x4_t a) { float32x2_t r; r.v[0] = a.v[2]; r.v[1] = a.v[3]; return r; }
static inline float32x4_t vaddq_f32(float32x4_t a, float32x4_t b) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] + b.v[i]; return r; }
static inline float32x4_t vsubq_f32(float32x4_t a, float32x4_t b) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] - b.v[i]; return r; }
static inline float32x4_t vmulq_f32(float32x4_t a, float32x4_t b) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b.v[i]; return r; }
static inline float32x4_t vmulq_n_f32(float32x4_t a, float b) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b; return r; }
#define vmulq_lane_f32(a, b, lane) vmulq_n_f32((a), (b).v[lane])
static inline float32x4_t vdupq_n_f32(float a) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a; return r; }
static inline uint32x4_t vdupq_n_u32(uint32_t a) { uint32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a; return r; }
static inline int32x4_t vdupq_n_s32(int32_t a) { int32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a; return r; }
static inline float32x4_t vabsq_f32(float32x4_t a) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = __builtin_fabsf(a.v[i]); return r; }
static inline float32x4_t vnegq_f32(float32x4_t a) { float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = -a.v[i]; return r; }
static inline float32x4_t vminq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r;
    for (int i = 0; i < 4; ++i) {
        if (__builtin_isnan(a.v[i]) || __builtin_isnan(b.v[i])) r.v[i] = __builtin_nanf("");
        else if (a.v[i] == 0.0f && b.v[i] == 0.0f) r.v[i] = (__builtin_signbit(a.v[i]) || __builtin_signbit(b.v[i])) ? -0.0f : 0.0f;
        else r.v[i] = a.v[i] < b.v[i] ? a.v[i] : b.v[i];
    }
    return r;
}
static inline float32x4_t vmaxq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r;
    for (int i = 0; i < 4; ++i) {
        if (__builtin_isnan(a.v[i]) || __builtin_isnan(b.v[i])) r.v[i] = __builtin_nanf("");
        else if (a.v[i] == 0.0f && b.v[i] == 0.0f) r.v[i] = (__builtin_signbit(a.v[i]) && __builtin_signbit(b.v[i])) ? -0.0f : 0.0f;
        else r.v[i] = a.v[i] > b.v[i] ? a.v[i] : b.v[i];
    }
    return r;
}
static inline uint32x4_t vceqq_f32(float32x4_t a, float32x4_t b) {
    uint32x4_t r;
    for (int i = 0; i < 4; ++i) r.v[i] = (!__builtin_isnan(a.v[i]) && !__builtin_isnan(b.v[i]) && a.v[i] == b.v[i]) ? 0xFFFFFFFFu : 0u;
    return r;
}
static inline int32x4_t vcvtq_s32_f32(float32x4_t a) {
    int32x4_t r;
    for (int i = 0; i < 4; ++i) {
        if (__builtin_isnan(a.v[i])) r.v[i] = 0;
        else if (a.v[i] >= 2147483648.0f) r.v[i] = 0x7FFFFFFF;
        else if (a.v[i] <= -2147483648.0f) r.v[i] = (int32_t)0x80000000u;
        else r.v[i] = (int32_t)a.v[i];
    }
    return r;
}
static inline float32x4_t vcvtq_f32_s32(int32x4_t a) {
    float32x4_t r;
    for (int i = 0; i < 4; ++i) r.v[i] = (float)a.v[i];
    return r;
}
static inline int32x4_t vbslq_s32(uint32x4_t m, int32x4_t a, int32x4_t b) {
    int32x4_t r;
    for (int i = 0; i < 4; ++i) r.v[i] = (int32_t)(((uint32_t)a.v[i] & m.v[i]) | ((uint32_t)b.v[i] & ~m.v[i]));
    return r;
}
static inline uint32x4_t vcgeq_f32(float32x4_t a, float32x4_t b) {
    uint32x4_t r;
    for (int i = 0; i < 4; ++i) r.v[i] = (!__builtin_isnan(a.v[i]) && !__builtin_isnan(b.v[i]) && a.v[i] >= b.v[i]) ? 0xFFFFFFFFu : 0u;
    return r;
}
static inline uint32x4_t vcltq_f32(float32x4_t a, float32x4_t b) {
    uint32x4_t r;
    for (int i = 0; i < 4; ++i) r.v[i] = (!__builtin_isnan(a.v[i]) && !__builtin_isnan(b.v[i]) && a.v[i] < b.v[i]) ? 0xFFFFFFFFu : 0u;
    return r;
}
static inline uint32x4_t vandq_u32(uint32x4_t a, uint32x4_t b) { uint32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] & b.v[i]; return r; }
#define vgetq_lane_f32(a, lane) ((a).v[lane])
static inline float32x4x4_t vld4q_f32(const float* p) {
    float32x4x4_t r;
    for (int c = 0; c < 4; ++c) for (int b = 0; b < 4; ++b) r.val[c].v[b] = p[b * 4 + c];
    return r;
}
