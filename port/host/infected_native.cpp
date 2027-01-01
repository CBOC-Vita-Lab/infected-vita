// See infected_native.hpp. Compiled without fast-math: comparisons with NaN and the order of additions are the guest's.
#include "infected_native.hpp"

#include <array>
#include <cstdio>
#include <cstring>

#include "psprecomp/exec.hpp"

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace infected::native {

using psprecomp::AllegrexContext;
namespace aot = psprecomp::arm_aot;

namespace {
// $a0..$a3 = 4..7, $t0..$t7 = 8..15, $s0..$s7 = 16..23, $sp = 29, $fp = 30.
constexpr std::uint32_t kHostMask = 0x05FFFFFFu;   // one arena: guest address -> offset (ARCHITECTURE.md, 1)
inline std::uint8_t *host(std::uint32_t guest) { return g_ram + (guest & kHostMask); }
template <class T> inline T &at(std::uint32_t guest) { return *reinterpret_cast<T *>(host(guest)); }
inline std::uint32_t &u32(std::uint32_t guest) { return at<std::uint32_t>(guest); }
inline bool overlap(std::uint32_t a, std::uint32_t a_bytes, std::uint32_t b, std::uint32_t b_bytes) {
    a &= kHostMask;
    b &= kHostMask;
    return a < b + b_bytes && b < a + a_bytes;
}
} // namespace

#if defined(__ARM_NEON)

// ---------------------------------------------------------------------------------------------------------------------
// Clip outcodes. The guest computes ten plane distances for one vertex at a time, keeps the last three codes on the stack
// and lists the triangles that cross a plane for the clipper.
//   $s2 offset of the vertex, $s1 its index, 0x80($sp) the count, $s4 the strip parity, $fp the list
//   sp+0x30, 0x40, 0x50 the last three positions; sp+0x60, 0x64, 0x68 their codes
namespace {
constexpr std::uint32_t kStripGlobals = 0x08AB0000u;
constexpr std::uint32_t kStride = kStripGlobals - 0x2DF0u, kPositions = kStripGlobals - 0x2DECu, kStripCuts = kStripGlobals - 0x2E30u,
                        kListCount = kStripGlobals - 0x2E2Cu;
constexpr std::uint32_t kListMax = 100u;

// 10 outcode bits (bit k: dot(plane k, position) - plane k.w < 0) for each of `count` vertices.
// The planes are held as columns: q4..q7 x, y, z, w of planes 0..3, q8..q11 of planes 4..7, q12..q15 of planes 8 and 9.
void outcodes(const float *planes, const std::uint8_t *vertex, std::uint32_t stride, std::uint32_t count, std::uint16_t *out) {
    alignas(16) float columns[3][4][4] = {};
    for (unsigned k = 0; k < 10; ++k)
        for (unsigned c = 0; c < 4; ++c) columns[k >> 2][c][k & 3] = planes[k * 4 + c];
    alignas(16) static const std::uint8_t bits[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 0, 0, 0, 0, 0, 0};
    const float *c = &columns[0][0][0];
    asm volatile(
        "vld1.32 {d8-d11}, [%[c]]!\n"
        "vld1.32 {d12-d15}, [%[c]]!\n"
        "vld1.32 {d16-d19}, [%[c]]!\n"
        "vld1.32 {d20-d23}, [%[c]]!\n"
        "vld1.32 {d24-d27}, [%[c]]!\n"
        "vld1.32 {d28-d31}, [%[c]]\n"
        "1:\n"
        "add %[p], %[v], #8\n"
        "vld1.32 {d0}, [%[v]], %[stride]\n"
        "vld1.32 {d1[]}, [%[p]]\n"
        "subs %[n], %[n], #1\n"
        "vmul.f32 q1, q4, d0[0]\n"
        "pld [%[v], #64]\n"
        "vmul.f32 q2, q8, d0[0]\n"
        "vmul.f32 q3, q12, d0[0]\n"
        "vmla.f32 q1, q5, d0[1]\n"
        "vmla.f32 q2, q9, d0[1]\n"
        "vmla.f32 q3, q13, d0[1]\n"
        "vmla.f32 q1, q6, d1[0]\n"
        "vmla.f32 q2, q10, d1[0]\n"
        "vmla.f32 q3, q14, d1[0]\n"
        "vsub.f32 q1, q1, q7\n"
        "vsub.f32 q2, q2, q11\n"
        "vsub.f32 q3, q3, q15\n"
        "vclt.f32 q1, q1, #0\n"
        "vclt.f32 q2, q2, #0\n"
        "vclt.f32 q3, q3, #0\n"
        "vld1.8 {d0-d1}, [%[bits]]\n"
        "vmovn.i32 d2, q1\n"
        "vmovn.i32 d3, q2\n"
        "vmovn.i32 d4, q3\n"
        "vmovn.i16 d2, q1\n"
        "vmovn.i16 d3, q2\n"
        "vand q1, q1, q0\n"
        "vpadd.i8 d2, d2, d3\n"
        "vpadd.i8 d2, d2, d2\n"
        "vpadd.i8 d2, d2, d2\n"
        "vst1.16 {d2[0]}, [%[out]]!\n"
        "bne 1b\n"
        : [c] "+r"(c), [v] "+r"(vertex), [n] "+r"(count), [out] "+r"(out), [p] "=&r"(planes)
        : [stride] "r"(stride), [bits] "r"(bits)
        : "cc", "memory", "q0", "q1", "q2", "q3", "q4", "q5", "q6", "q7", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15");
}
} // namespace

std::uint32_t outcode_block(AllegrexContext &ctx) {
    auto &r = ctx.gpr;
    const std::uint32_t sp = r[29];
    const std::int32_t remaining = static_cast<std::int32_t>(u32(sp + 0x80u)) - static_cast<std::int32_t>(r[17]);
    if (remaining < 2) return aot::kNativeBlockDeclined;       // the last vertex is the original's
    static constexpr float kWeights[10] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512};
    if (u32(kStripCuts) != 0u || r[8] != kStripGlobals || r[21] != kStripGlobals || r[22] != kStripGlobals || r[19] != 0x1Fu ||
        r[4] != sp + 0x30u || std::memcmp(&ctx.vfpu[0x11 * 4], kWeights, sizeof kWeights) != 0)
        return aot::kNativeBlockDeclined;
    const std::uint32_t stride = u32(kStride), base = u32(kPositions);
    // Codes are computed ahead of the list writes, so the list must not be part of the vertices.
    if (overlap(base + r[18], stride * static_cast<std::uint32_t>(remaining), r[30], kListMax * 8u)) return aot::kNativeBlockDeclined;
    std::uint32_t todo = static_cast<std::uint32_t>(remaining) - 1u, done = 0u;
    std::uint32_t c0 = u32(sp + 0x60u), c1 = u32(sp + 0x64u), c2 = u32(sp + 0x68u);
    std::uint32_t listed = u32(kListCount);
    const std::uint32_t listed_before = listed, first = r[18], parity = r[20];
    std::uint16_t codes[64];
    bool stopped = false;
    while (todo != 0u && !stopped) {
        const std::uint32_t n = todo < 64u ? todo : 64u;
        outcodes(&ctx.vfpu[0], host(base + first + done * stride), stride, n, codes);
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t code = codes[i];
            const std::uint32_t inside = c1 & c2 & code & 0x1Fu;
            if (inside != 0x1Fu && (c1 | c2 | code) == 0x3FFu) {
                if (listed >= kListMax) { stopped = true; break; }   // the original empties the list first (0x08936E08)
                std::uint32_t *entry = &u32(r[30] + listed * 8u);
                entry[0] = first + done * stride;
                entry[1] = (inside << 1) | ((parity + done) & 1u);
                ++listed;
            }
            c0 = c1; c1 = c2; c2 = code;
            ++done;
        }
        todo -= n;
    }
    if (done == 0u) return aot::kNativeBlockDeclined;
    // The three positions slide down one place per vertex; the fourth word travels with its position.
    std::uint32_t *slot = &u32(sp + 0x30u);
    const auto vertex_words = [&](std::uint32_t back) {   // position of the vertex `back` before the last one done
        return reinterpret_cast<const std::uint32_t *>(host(base + first + (done - 1u - back) * stride));
    };
    std::uint32_t w[12];
    const std::uint32_t fourth = slot[11];
    for (std::uint32_t s = 0; s < 3u; ++s) {          // s = 0, 1, 2: sp+0x30, 0x40, 0x50
        const std::uint32_t back = 2u - s;
        if (back < done) {
            const std::uint32_t *v = vertex_words(back);
            w[s * 4] = v[0]; w[s * 4 + 1] = v[1]; w[s * 4 + 2] = v[2]; w[s * 4 + 3] = fourth;
        } else {
            const std::uint32_t *o = slot + (s + done) * 4u;   // still one of the old positions
            w[s * 4] = o[0]; w[s * 4 + 1] = o[1]; w[s * 4 + 2] = o[2]; w[s * 4 + 3] = o[3];
        }
    }
    std::memcpy(slot, w, sizeof w);
    slot[12] = c0; slot[13] = c1; slot[14] = c2;
    if (listed != listed_before) u32(kListCount) = listed;
    r[17] += done;
    r[18] += done * stride;
    r[20] += done;
    return aot::kNativeBlockResume;
}

// ---------------------------------------------------------------------------------------------------------------------
// Skinning. $a0 out (packed normal, position), $a1 in, $a2 four weights (u8), $a3 four bone numbers (u8), $t1 stride of the
// inputs, $t2 of the output, $t3 the bone matrices (4x4, rows), $v0 the vertex, $t0 the count.
std::uint32_t skin_block(AllegrexContext &ctx) {
    auto &r = ctx.gpr;
    const std::int32_t todo = static_cast<std::int32_t>(r[8]) - static_cast<std::int32_t>(r[2]) - 1;
    if (todo < 1) return aot::kNativeBlockDeclined;            // the last vertex is the original's
    const std::uint32_t in_stride = r[9], out_stride = r[10];
    std::uint8_t *out = host(r[4]);
    const std::uint8_t *in = host(r[5]), *weights = host(r[6]), *bones = host(r[7]), *palette = host(r[11]);
    const float32x4_t scale_weight = vdupq_n_f32(0x1.010102p-8f), scale_normal = vdupq_n_f32(0x1p24f);
    for (std::int32_t i = 0; i < todo; ++i) {
        const float *m0 = reinterpret_cast<const float *>(palette + (std::uint32_t{bones[0]} << 6));
        const float *m1 = reinterpret_cast<const float *>(palette + (std::uint32_t{bones[1]} << 6));
        const float *m2 = reinterpret_cast<const float *>(palette + (std::uint32_t{bones[2]} << 6));
        const float *m3 = reinterpret_cast<const float *>(palette + (std::uint32_t{bones[3]} << 6));
        __builtin_prefetch(in + 2 * in_stride);
        const uint8x8_t w8 = vreinterpret_u8_u32(vld1_dup_u32(reinterpret_cast<const std::uint32_t *>(weights)));
        const float32x4_t w = vmulq_f32(vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(w8)))), scale_weight);
        const float32x2_t w01 = vget_low_f32(w), w23 = vget_high_f32(w);
        // The four rows of the blended matrix, ((m0 w0 + m1 w1) + m2 w2) + m3 w3.
        float32x4_t row[4];
        for (unsigned j = 0; j < 4; ++j) row[j] = vmulq_lane_f32(vld1q_f32(m0 + 4 * j), w01, 0);
        for (unsigned j = 0; j < 4; ++j) row[j] = vmlaq_lane_f32(row[j], vld1q_f32(m1 + 4 * j), w01, 1);
        for (unsigned j = 0; j < 4; ++j) row[j] = vmlaq_lane_f32(row[j], vld1q_f32(m2 + 4 * j), w23, 0);
        for (unsigned j = 0; j < 4; ++j) row[j] = vmlaq_lane_f32(row[j], vld1q_f32(m3 + 4 * j), w23, 1);
        const int8x8_t n8 = vreinterpret_s8_u32(vld1_dup_u32(reinterpret_cast<const std::uint32_t *>(in)));
        const float32x4_t n = vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(n8))));
        const float32x2_t pxy = vld1_f32(reinterpret_cast<const float *>(in + 4));
        const float32x2_t pz = vld1_dup_f32(reinterpret_cast<const float *>(in + 12));
        float32x4_t normal = vmulq_lane_f32(row[0], vget_low_f32(n), 0);
        float32x4_t position = vmulq_lane_f32(row[0], pxy, 0);
        normal = vmlaq_lane_f32(normal, row[1], vget_low_f32(n), 1);
        position = vmlaq_lane_f32(position, row[1], pxy, 1);
        normal = vmlaq_lane_f32(normal, row[2], vget_high_f32(n), 0);
        position = vmlaq_lane_f32(position, row[2], pz, 0);
        // The fourth byte of the packed normal is the top byte of the last weight (0 or 1): the original packs that lane too.
        normal = vcombine_f32(vget_low_f32(normal), vreinterpret_f32_u32(vext_u32(
                     vrev64_u32(vreinterpret_u32_f32(vget_high_f32(normal))), vrev64_u32(vreinterpret_u32_f32(w23)), 1)));
        position = vaddq_f32(position, row[3]);
        const int32x4_t fixed = vcvtq_s32_f32(vmulq_f32(normal, scale_normal));
        const uint16x4_t top16 = vshrn_n_u32(vreinterpretq_u32_s32(fixed), 16);
        const uint8x8_t top8 = vshrn_n_u16(vcombine_u16(top16, top16), 8);
        vst1_lane_u32(reinterpret_cast<std::uint32_t *>(out), vreinterpret_u32_u8(top8), 0);
        vst1_f32(reinterpret_cast<float *>(out + 4), vget_low_f32(position));
        vst1q_lane_f32(reinterpret_cast<float *>(out + 12), position, 2);
        out += out_stride; in += in_stride; weights += in_stride; bones += in_stride;
    }
    const std::uint32_t n = static_cast<std::uint32_t>(todo);
    r[2] += n;
    r[4] += n * out_stride;
    r[5] += n * in_stride;
    r[6] += n * in_stride;
    r[7] += n * in_stride;
    return aot::kNativeBlockResume;
}

// ---------------------------------------------------------------------------------------------------------------------
// Bone palette: matrix $a0[i] x matrix 8($s0)[i] -> $s3[i], fourth elements taken as 0, 0, 0, 1; the same product as the
// function hooked as "affine_mul44". $a2 the bone, 4($s0) the count, $a1 the offset into the second array.
std::uint32_t palette_block(AllegrexContext &ctx) {
    auto &r = ctx.gpr;
    const std::int32_t todo = static_cast<std::int32_t>(u32(r[16] + 4u)) - static_cast<std::int32_t>(r[6]) - 1;
    if (todo < 1) return aot::kNativeBlockDeclined;
    const float32x4_t zero = vdupq_n_f32(0.f);
    for (std::int32_t i = 0; i < todo; ++i) {
        const float *a = &at<float>(r[4]), *b = &at<float>(u32(r[16] + 8u) + r[5]);
        __builtin_prefetch(a + 32);
        __builtin_prefetch(b + 32);
        const std::uint32_t flags = reinterpret_cast<const std::uint32_t *>(a)[3] & reinterpret_cast<const std::uint32_t *>(b)[3];
        const float32x4_t b0 = vsetq_lane_f32(0.f, vld1q_f32(b), 3), b1 = vsetq_lane_f32(0.f, vld1q_f32(b + 4), 3);
        const float32x4_t b2 = vsetq_lane_f32(0.f, vld1q_f32(b + 8), 3), b3 = vsetq_lane_f32(1.f, vld1q_f32(b + 12), 3);
        const float32x4_t b3_times_0 = vmulq_f32(b3, zero);
        float32x2_t xy[4], z[4];
        for (unsigned j = 0; j < 4; ++j) { xy[j] = vld1_f32(a + 4 * j); z[j] = vld1_dup_f32(a + 4 * j + 2); }
        float32x4_t row[4];
        for (unsigned j = 0; j < 4; ++j) row[j] = vmulq_lane_f32(b0, xy[j], 0);
        for (unsigned j = 0; j < 4; ++j) row[j] = vmlaq_lane_f32(row[j], b1, xy[j], 1);
        for (unsigned j = 0; j < 4; ++j) row[j] = vmlaq_lane_f32(row[j], b2, z[j], 0);
        for (unsigned j = 0; j < 4; ++j) row[j] = vaddq_f32(row[j], j == 3 ? b3 : b3_times_0);
        float *out = &at<float>(r[19]);
        for (unsigned j = 0; j < 4; ++j) vst1q_f32(out + 4 * j, row[j]);
        reinterpret_cast<std::uint32_t *>(out)[3] = flags;
        r[6] += 1u; r[5] += 0x40u; r[4] += 0x40u; r[19] += 0x40u;
    }
    return aot::kNativeBlockResume;
}

// ---------------------------------------------------------------------------------------------------------------------
// Sprite vertices: { float u, v; u32 colour; float x, y, z } at $a0 -> { s16 u, v; u32 colour; s16 x, y, z, - } at $s1, with
// u and v scaled by $f22 and $f20 first. $a1 the vertex, $s0 the count.
std::uint32_t sprites_block(AllegrexContext &ctx) {
    auto &r = ctx.gpr;
    const std::int32_t todo = static_cast<std::int32_t>(r[16]) - static_cast<std::int32_t>(r[5]) - 1;
    if (todo < 1) return aot::kNativeBlockDeclined;
    if (overlap(r[4], static_cast<std::uint32_t>(todo) * 0x18u, r[17], static_cast<std::uint32_t>(todo) * 0x10u)) return aot::kNativeBlockDeclined;
    const std::uint8_t *in = host(r[4]);
    std::uint8_t *out = host(r[17]);
    float32x2_t scale = vdup_n_f32(ctx.fpr[22]);
    scale = vset_lane_f32(ctx.fpr[20], scale, 1);
    const int32x4_t nan_value = vdupq_n_s32(0x7FFFFFFF);       // trunc.w.s of a NaN; vcvt gives 0
    for (std::int32_t i = 0; i < todo; ++i) {
        const float *f = reinterpret_cast<const float *>(in);
        __builtin_prefetch(in + 96);
        const float32x4_t a = vcombine_f32(vmul_f32(vld1_f32(f), scale), vld1_f32(f + 3));   // u, v, x, y
        const float32x4_t b = vcombine_f32(vld1_dup_f32(f + 5), vdup_n_f32(0.f));             // z
        const int32x4_t ia = vbslq_s32(vceqq_f32(a, a), vcvtq_s32_f32(a), nan_value);
        const int32x4_t ib = vbslq_s32(vceqq_f32(b, b), vcvtq_s32_f32(b), nan_value);
        const uint32x2_t uv_xy_lo = vreinterpret_u32_s16(vmovn_s32(ia)), z16 = vreinterpret_u32_s16(vmovn_s32(ib));
        const std::uint32_t colour = reinterpret_cast<const std::uint32_t *>(in)[2];
        vst1_lane_u32(reinterpret_cast<std::uint32_t *>(out), uv_xy_lo, 0);
        reinterpret_cast<std::uint32_t *>(out)[1] = colour;
        vst1_lane_u32(reinterpret_cast<std::uint32_t *>(out + 8), uv_xy_lo, 1);
        vst1_lane_u16(reinterpret_cast<std::uint16_t *>(out + 12), vreinterpret_u16_u32(z16), 0);
        in += 0x18; out += 0x10;
    }
    const std::uint32_t n = static_cast<std::uint32_t>(todo);
    r[4] += n * 0x18u;
    r[5] += n;
    r[17] += n * 0x10u;
    return aot::kNativeBlockResume;
}

#else   // not ARM: nothing to accelerate, and nothing calls these outside the test

std::uint32_t outcode_block(AllegrexContext &) { return aot::kNativeBlockDeclined; }
std::uint32_t skin_block(AllegrexContext &) { return aot::kNativeBlockDeclined; }
std::uint32_t palette_block(AllegrexContext &) { return aot::kNativeBlockDeclined; }
std::uint32_t sprites_block(AllegrexContext &) { return aot::kNativeBlockDeclined; }

#endif

// ---------------------------------------------------------------------------------------------------------------------
// Segment against the triangles of a mesh. 0x08911EA0 takes the next entry { node, t0, t1 } from the traversal stack at
// sp+0x3A0 (its top is kept at sp+0x52C), walks down to a leaf, and tests the leaf's triangles; a hit goes to a callback.
// The native code does all of that up to the first triangle that passes the original's four tests, and hands that one to
// the original (exit 1), or finds the stack empty (exit 2). Plain scalar arithmetic in the original's order, because the
// guest does this on the FPU: the same VFP instructions give the same bits whatever the flush-to-zero setting is.
std::uint32_t collision_block(AllegrexContext &ctx) {
    constexpr std::uint32_t kFoundTriangle = aot::kNativeBlockResume + 1u, kStackEmpty = aot::kNativeBlockResume + 2u;
    auto &r = ctx.gpr;
    const std::uint32_t sp = r[29];
    const std::uint32_t bottom = sp + 0x3A0u;
    if (r[19] != sp + 0x380u || r[23] != 0xFFu || u32(sp + 0x364u) != r[20] || r[4] < bottom || r[4] > sp + 0x520u)
        return aot::kNativeBlockDeclined;
    const std::uint32_t mesh = r[20], nodes = u32(mesh + 0x20u), order = u32(mesh + 0x24u);
    const std::uint32_t triangles = r[22], vertices = r[17];
    const std::uint8_t *axis_data = host(sp + 0x368u);   // origin +0, direction +0xC, 1/direction +0x18, tolerance +0x24
    const auto axis = [axis_data](std::uint32_t offset) { float f; std::memcpy(&f, axis_data + offset, 4); return f; };
    const float zero = ctx.fpr[20], min_det = ctx.fpr[24], range_scale = ctx.fpr[26];
    const float ox = at<float>(sp + 0x20u), oy = at<float>(sp + 0x24u), oz = at<float>(sp + 0x28u);
    const float dx = at<float>(sp + 0x2Cu), dy = at<float>(sp + 0x30u), dz = at<float>(sp + 0x34u);
    // Between two nodes the whole state is the stack and its top, so the original can take over at any node: it does when the
    // stack is about to reach the word at sp+0x52C (it does not check, and a real tree is not that deep).
    std::uint32_t top = r[4];
    struct Entry { std::uint32_t node; float t0, t1; };
    static_assert(sizeof(Entry) == 12);
    const auto leave_at = [&r](std::uint32_t entry) {
        r[4] = entry;                                 // the block stores it at sp+0x52C itself
        return aot::kNativeBlockResume;
    };
    for (;;) {
        Entry *e = &at<Entry>(top);
        std::uint32_t head = u32(e->node);
        while (((head >> 8) & 0xFFu) == 0xFFu) {
            const std::uint32_t child = nodes + (head >> 16) * 16u;   // two children of 8 bytes
            const std::uint8_t *c = host(child);
            const std::uint32_t k = c[0] & 0xCu;
            const float direction = axis(0xCu + k), origin = axis(k), tolerance = axis(0x24u + k);
            float upper, lower;
            std::memcpy(&upper, c + 12, 4);
            std::memcpy(&lower, c + 4, 4);
            const float far_ = origin + e->t1 * direction, near_ = origin + e->t0 * direction;
            upper = upper - tolerance;
            lower = lower + tolerance;
            if (!(direction <= zero)) {
                if (far_ < upper) {
                    e->node = child;
                } else if (lower < near_) {
                    e->node = child + 8u;
                } else {
                    if (top + 24u > sp + 0x52Cu) return leave_at(top);
                    const float inverse = axis(0x18u + k);
                    e[1] = {child, e->t0, e->t1};
                    if (!(far_ <= lower)) e[1].t1 = e[1].t1 + inverse * (lower - far_);
                    e[0].node = child + 8u;
                    if (!(upper <= near_)) e[0].t0 = e[0].t0 + inverse * (upper - near_);
                    top += 12u;
                    ++e;
                }
            } else {
                if (!(far_ <= lower)) {
                    e->node = child + 8u;
                } else if (!(upper <= near_)) {
                    e->node = child;
                } else {
                    if (top + 24u > sp + 0x52Cu) return leave_at(top);
                    const float inverse = axis(0x18u + k);
                    e[1] = {child + 8u, e->t0, e->t1};
                    if (far_ < upper) e[1].t1 = e[1].t1 + inverse * (upper - far_);
                    e[0].node = child;
                    if (lower < near_) e[0].t0 = e[0].t0 + inverse * (lower - near_);
                    top += 12u;
                    ++e;
                }
            }
            head = u32(e->node);
        }

        const std::uint32_t begin = head >> 16, end = begin + ((head >> 8) & 0xFFu);
        for (std::uint32_t t = begin; t < end; ++t) {
            const std::uint32_t number = order != 0u ? at<std::uint16_t>(order + t * 2u) : t;
            const std::uint16_t *corner = &at<std::uint16_t>(triangles + number * 8u);
            const float *v0 = &at<float>(vertices + corner[0] * 12u), *v1 = &at<float>(vertices + corner[1] * 12u),
                        *v2 = &at<float>(vertices + corner[2] * 12u);
            const float x0 = v0[0], y0 = v0[1], z0 = v0[2];
            const float e2x = v2[0] - x0, e2y = v2[1] - y0, e2z = v2[2] - z0;
            const float e1x = v1[0] - x0, e1y = v1[1] - y0, e1z = v1[2] - z0;
            const float px = dy * e2z - dz * e2y, py = dz * e2x - dx * e2z, pz = dx * e2y - dy * e2x;
            const float det = (e1x * px + e1y * py) + e1z * pz;
            if (det <= min_det) continue;
            const float sx = ox - x0, sy = oy - y0, sz = oz - z0;
            const float u = (sx * px + sy * py) + sz * pz;
            const float low = det * range_scale, high = det - low;
            if (!(low <= u) || high < u) continue;
            const float qx = sy * e1z - sz * e1y, qy = sz * e1x - sx * e1z, qz = sx * e1y - sy * e1x;
            const float v = (dx * qx + dy * qy) + dz * qz;
            if (!(low <= v) || !(u + v <= high)) continue;
            const float hit = (e2x * qx + e2y * qy) + e2z * qz;
            if (hit < low || !(hit <= high)) continue;
            u32(sp + 0x52Cu) = top;
            r[16] = t;
            r[18] = end;
            return kFoundTriangle;
        }
        if (top <= bottom) {
            u32(sp + 0x52Cu) = top;
            r[16] = end & 0xFFFFu;
            r[18] = end;
            return kStackEmpty;
        }
        top -= 12u;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
namespace {

struct Function {
    const char *name;            // in the log
    const char *key;             // switch
    std::uint32_t start, words;  // the guest function that holds the loop
    std::uint64_t hash;          // FNV-1a of its code after relocation
    int slot;                    // block hook, or -1: a hook of the compiler, by name
    std::uint32_t block;
    std::array<std::uint32_t, 2> exits;
    aot::NativeBlockFn fn;
};

constexpr std::array<Function, 6> kFunctions{{
    {"outcode", "native_outcode", 0x08935F54u, 941u, 0xCD3B941056877658ull, kOutcode, 0x089363A4u, {0u, 0u}, &outcode_block},
    {"skin", "native_skin", 0x08922958u, 121u, 0xFD6743526CC34C6Full, kSkin, 0x08922980u, {0u, 0u}, &skin_block},
    {"palette", "native_matrix", 0x089205A4u, 191u, 0xE4AEFCFD3C7FF91Dull, kPalette, 0x089207C8u, {0u, 0u}, &palette_block},
    {"matrix", "native_matrix", 0x08985F20u, 21u, 0x516FC7DE5998981Eull, -1, 0u, {0u, 0u}, nullptr},
    {"sprites", "native_sprites", 0x089A573Cu, 89u, 0x8390C7003A2B8DE5ull, kSprites, 0x089A57D4u, {0u, 0u}, &sprites_block},
    {"collision", "native_collision", 0x089118B0u, 746u, 0xA6CC8C8DFBF23F36ull, kCollision, 0x08911EA0u, {0x089120B8u, 0x0891240Cu}, &collision_block},
}};

bool g_installed[kSlotCount] = {};

} // namespace

void install(const psprecomp::GuestMemory &memory, aot::AotCompileOptions &opts, const std::function<bool(const char *)> &enabled,
             const std::function<void(const std::string &)> &log) {
#if defined(__ARM_NEON)
    std::string on, off;
    for (const Function &f : kFunctions) {
        std::uint64_t hash = 14695981039346656037ull;
        for (std::uint32_t i = 0; i < f.words; ++i) {
            const std::uint32_t word = memory.load32(f.start + i * 4u);
            for (unsigned shift = 0; shift < 32u; shift += 8u) hash = (hash ^ ((word >> shift) & 0xFFu)) * 1099511628211ull;
        }
        const bool same = hash == f.hash;
        if (!same || !enabled("native_fns") || !enabled(f.key)) {
            off += std::string(off.empty() ? "" : ", ") + f.name + (same ? " (switched off)" : " (other code)");
            continue;
        }
        on += std::string(on.empty() ? "" : ", ") + f.name;
        if (f.slot < 0) {
            opts.hook_overrides[f.start] = "affine_mul44";
            continue;
        }
        aot::AotBlockHook hook;
        hook.pc = f.block;
        hook.slot = static_cast<std::uint32_t>(f.slot);
        for (const std::uint32_t exit_pc : f.exits) if (exit_pc != 0u) hook.exits.push_back(exit_pc);
        opts.block_hooks.push_back(std::move(hook));
        aot::set_native_block_fn(static_cast<unsigned>(f.slot), f.fn);
        g_installed[f.slot] = true;
    }
    log("[native] installed: " + (on.empty() ? std::string("none") : on) + (off.empty() ? "" : " | original code: " + off));
#else
    (void)memory; (void)opts; (void)enabled; (void)log; (void)kFunctions;
#endif
}

std::string stats() {
    std::string out;
    for (const Function &f : kFunctions) {
        if (f.slot < 0 || !g_installed[f.slot]) continue;
        const aot::NativeBlockStats s = aot::native_block_stats(static_cast<unsigned>(f.slot));
        char text[80];
        std::snprintf(text, sizeof text, "%s%s %u/%u", out.empty() ? "" : " ", f.name, static_cast<unsigned>(s.handled), static_cast<unsigned>(s.declined));
        out += text;
    }
    return out;
}

} // namespace infected::native
