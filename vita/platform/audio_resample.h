// audio_resample.h - the pump's sample-rate conversion core: 4-point cubic (Catmull-Rom) interpolation of interleaved stereo s16.
// Header only and free of platform calls, so the Vita pump (platform/vita/audio_vita.cpp) and the host test (selftest/t_resample_host.cpp)
// run the same code. It replaced a 2-point linear interpolator, which folds the top octave of a 44.1 kHz stream back into the audible
// band as a thin hiss (about -25 dB at 20 kHz) and rolls off 10 kHz by 1.5 dB.
#pragma once

#include <stddef.h>
#include <stdint.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace plat {

inline int16_t resample_clip16(float v) {
    v += v >= 0.0f ? 0.5f : -0.5f;
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)v;
}

// Source frames s[0 .. n): s[0] is the frame BEFORE the first one that output positions are measured from (the history frame the
// cubic needs on the left). `pos` is a 16.16 position measured from s[1]; each output frame advances it by `step` (source frames per
// output frame, 16.16). Writes up to `max_out` frames and stops early when the next one would need a frame at or past s[n]
// (it needs s[idx] .. s[idx + 3] with idx = pos >> 16). Returns the number of frames written; `pos` is left at the next one.
inline size_t resample_cubic(const int16_t* s, uint32_t n, uint32_t& pos, uint32_t step, int16_t* out, size_t max_out) {
    size_t i = 0;
#if defined(__ARM_NEON)
    const float32x2_t zero = vdup_n_f32(0.0f);
    const float32x2_t half_pos = vdup_n_f32(0.5f);
    const float32x2_t half_neg = vdup_n_f32(-0.5f);
    const float32x2_t min_v = vdup_n_f32(-32768.0f);
    const float32x2_t max_v = vdup_n_f32(32767.0f);
#endif
    for (; i < max_out; i++) {
        const uint32_t idx = pos >> 16;
        if (idx + 4 > n) break;
        const float f = (float)(pos & 0xFFFFu) * (1.0f / 65536.0f);
        const float f2 = f * f;
        const float f3 = f2 * f;
        // Catmull-Rom basis weights computed once for both channels.
        const float w0 = -0.5f * f + f2 - 0.5f * f3;
        const float w1 = 1.0f - 2.5f * f2 + 1.5f * f3;
        const float w2 = 0.5f * f + 2.0f * f2 - 1.5f * f3;
        const float w3 = -0.5f * f2 + 0.5f * f3;
        const int16_t* p = s + 2 * (size_t)idx;
#if defined(__ARM_NEON)
        const int16x4_t p01 = vld1_s16(p);
        const int16x4_t p23 = vld1_s16(p + 4);
        const float32x4_t f01 = vcvtq_f32_s32(vmovl_s16(p01));
        const float32x4_t f23 = vcvtq_f32_s32(vmovl_s16(p23));
        float32x2_t acc = vmul_n_f32(vget_low_f32(f01), w0);
        acc = vmla_n_f32(acc, vget_high_f32(f01), w1);
        acc = vmla_n_f32(acc, vget_low_f32(f23), w2);
        acc = vmla_n_f32(acc, vget_high_f32(f23), w3);
        acc = vmax_f32(min_v, vmin_f32(max_v, vadd_f32(acc, vbsl_f32(vclt_f32(acc, zero), half_neg, half_pos))));
        const int16x4_t res = vqmovn_s32(vcombine_s32(vcvt_s32_f32(acc), vdup_n_s32(0)));
        out[2 * i] = vget_lane_s16(res, 0);
        out[2 * i + 1] = vget_lane_s16(res, 1);
#else
        const float l = w0 * p[0] + w1 * p[2] + w2 * p[4] + w3 * p[6];
        const float r = w0 * p[1] + w1 * p[3] + w2 * p[5] + w3 * p[7];
        out[2 * i] = resample_clip16(l);
        out[2 * i + 1] = resample_clip16(r);
#endif
        pos += step;
    }
    return i;
}

// Source frames one call of resample_cubic for `frames` output frames from position `pos` may touch (the staging buffer must hold
// at least this many frames, history frame included).
inline uint32_t resample_cubic_need(uint32_t pos, uint32_t step, uint32_t frames) {
    return (uint32_t)((((uint64_t)pos + (uint64_t)step * (frames ? frames - 1 : 0)) >> 16) + 4);
}

}  // namespace plat
