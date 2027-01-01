// Differential test of port/host/infected_native.cpp against scalar models of the loops it stands in for.
//   port/tests/run.sh PORTABLEKIT_DIR      (ARM code: runs under qemu-arm on another machine)
// All data is made up here: random matrices, vertices, trees. For every case the native function runs first; if it handled
// the call, the model runs the same number of iterations on a copy, and registers and memory have to be equal bit for bit
// (two NaNs count as equal). If it declined, nothing may have changed. Each kernel also has to see both outcomes, and a
// result spoiled on purpose has to be noticed.
#include "../host/infected_native.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "psprecomp/exec.hpp"

using psprecomp::AllegrexContext;
using namespace infected::native;
namespace aot = psprecomp::arm_aot;

namespace {
constexpr std::uint32_t kRam = 0x08A80000u, kWindow = 0x00100000u;   // every address the tests use lies in here
std::vector<std::uint8_t> g_copy(kWindow);
std::mt19937 rng(1);
std::uint32_t rnd(std::uint32_t n) { return rng() % n; }
float real(float scale = 100.f) { return (static_cast<float>(rng() & 0xFFFFFFu) / 8388608.f - 1.f) * scale; }
float odd_real() {   // now and then something unusual
    switch (rnd(40)) {
    case 0: return 0.f;
    case 1: return -0.f;
    case 2: return INFINITY;
    case 3: return NAN;
    case 4: return real(1e-39f);
    case 5: return real(1e30f);
    default: return real();
    }
}
std::uint8_t *mem(std::uint32_t a) { return g_ram + (a & 0x05FFFFFFu); }
template <class T> T get(std::uint32_t a) { T v; std::memcpy(&v, mem(a), sizeof v); return v; }
template <class T> void put(std::uint32_t a, T v) { std::memcpy(mem(a), &v, sizeof v); }
std::uint32_t lw(std::uint32_t a) { return get<std::uint32_t>(a); }
float lf(std::uint32_t a) { return get<float>(a); }
bool same(std::uint32_t x, std::uint32_t y) { return x == y || ((x & 0x7FFFFFFFu) > 0x7F800000u && (y & 0x7FFFFFFFu) > 0x7F800000u); }
std::int32_t trunc_w(float f) {   // trunc.w.s
    if (std::isnan(f) || f >= 2147483648.f) return 0x7FFFFFFF;
    if (f < -2147483648.f) return static_cast<std::int32_t>(0x80000000u);
    return static_cast<std::int32_t>(f);
}

int failures = 0;
struct Tally { unsigned handled = 0, declined = 0, steps = 0; };

void set_flush_to_zero() {   // as on the Vita (vfp_ftz=1): NEON always flushes, so the model has to
#if defined(__arm__)
    std::uint32_t f;
    asm volatile("vmrs %0, fpscr" : "=r"(f));
    f |= 1u << 24;
    asm volatile("vmsr fpscr, %0" : : "r"(f));
#endif
}

// Runs `native` on the prepared state, then `model(ctx, result, before)` on the state from before; compares.
template <class Model>
bool compare(const char *name, aot::NativeBlockFn native, AllegrexContext &ctx, Tally &tally, Model model, bool spoil = false) {
    static std::vector<std::uint8_t> before(kWindow);
    const AllegrexContext start = ctx;
    std::memcpy(before.data(), mem(kRam), kWindow);
    const std::uint32_t result = native(ctx);
    AllegrexContext after = ctx;
    std::memcpy(g_copy.data(), mem(kRam), kWindow);
    std::memcpy(mem(kRam), before.data(), kWindow);
    ctx = start;
    if (result != aot::kNativeBlockDeclined) {
        ++tally.handled;
        tally.steps += model(ctx, result, after);
    } else {
        ++tally.declined;
    }
    if (spoil) g_copy[after.gpr[29] - kRam] ^= 1u;
    int bad = 0;
    for (std::uint32_t i = 0; i < kWindow; i += 4u) {
        std::uint32_t x, y;
        std::memcpy(&x, mem(kRam) + i, 4);
        std::memcpy(&y, &g_copy[i], 4);
        if (!same(x, y)) { if (!spoil && bad < 4) std::printf("  %s: %08X model %08X native %08X\n", name, kRam + i, x, y); ++bad; }
    }
    for (unsigned k = 0; k < 32; ++k)
        if (ctx.gpr[k] != after.gpr[k]) { if (!spoil && bad < 8) std::printf("  %s: r%u model %08X native %08X\n", name, k, ctx.gpr[k], after.gpr[k]); ++bad; }
    if (std::memcmp(&ctx.vfpu, &after.vfpu, sizeof ctx.vfpu) != 0 || std::memcmp(&ctx.fpr, &after.fpr, sizeof ctx.fpr) != 0) ++bad;
    if (bad != 0 && !spoil) { ++failures; std::printf("%s: %d differences (result %u)\n", name, bad, result); }
    return bad == 0;
}

// ---- outcodes
unsigned outcode_model(AllegrexContext &ctx, std::uint32_t, AllegrexContext &after) {
    auto &r = ctx.gpr;
    unsigned steps = 0;
    while (r[17] != after.gpr[17] && steps < 100000u) {
        const std::uint32_t sp = r[29];
        std::memmove(mem(sp + 0x30u), mem(sp + 0x40u), 32);
        const std::uint32_t v = lw(0x08AAD214u) + r[18];
        std::memcpy(mem(sp + 0x50u), mem(v), 12);
        put(sp + 0x60u, lw(sp + 0x64u));
        put(sp + 0x64u, lw(sp + 0x68u));
        const float x = lf(v), y = lf(v + 4u), z = lf(v + 8u);
        std::uint32_t code = 0;
        for (unsigned k = 0; k < 10; ++k) {
            const float *p = &ctx.vfpu[k * 4];
            const float d = (x * p[0] + y * p[1]) + (z * p[2] + 0.f);
            if (d - p[3] < 0.f) code |= 1u << k;
        }
        put(sp + 0x68u, code);
        const std::uint32_t all = lw(sp + 0x60u) & lw(sp + 0x64u) & code & 0x1Fu, any = lw(sp + 0x60u) | lw(sp + 0x64u) | code;
        if (all != 0x1Fu && any == 0x3FFu) {
            const std::uint32_t n = lw(0x08AAD1D4u);
            if (n >= 100u) { std::printf("  outcode: native ran past a full list\n"); ++failures; return steps; }
            put(r[30] + n * 8u, r[18]);
            put(r[30] + n * 8u + 4u, (all << 1) | (r[20] & 1u));
            put(0x08AAD1D4u, n + 1u);
        }
        r[18] += lw(0x08AAD210u);
        ++r[20];
        ++r[17];
        ++steps;
    }
    return steps;
}

void outcode_case(Tally &t, bool spoil = false) {
    AllegrexContext ctx{};
    auto &r = ctx.gpr;
    const std::uint32_t sp = kRam + 0x1000u, list = 0x08B04120u, vertices = kRam + 0x40000u + rnd(4) * 4u;
    const std::uint32_t count = 1u + rnd(rnd(4) == 0 ? 300u : 20u), stride = 12u + 4u * rnd(8);
    r[29] = sp; r[4] = sp + 0x30u; r[8] = r[21] = r[22] = 0x08AB0000u; r[19] = 0x1Fu; r[30] = list;
    r[17] = rnd(3); r[18] = stride * r[17]; r[20] = rnd(9);
    put(sp + 0x80u, count + r[17]);
    put(0x08AAD210u, stride); put(0x08AAD214u, vertices); put(0x08AAD1D0u, rnd(20) == 0 ? 1u : 0u);
    put(0x08AAD1D4u, rnd(3) == 0 ? 90u + rnd(11) : rnd(60));
    for (unsigned i = 0; i < 12; ++i) put(sp + 0x30u + i * 4u, rng());
    for (unsigned i = 0; i < 3; ++i) put(sp + 0x60u + i * 4u, rnd(1024));
    const bool wild = rnd(5) == 0;
    for (unsigned i = 0; i < 40; ++i) ctx.vfpu[i] = wild ? odd_real() : i % 4 == 3 ? real(40.f) : real(1.f);
    for (unsigned i = 0; i < 12; ++i) ctx.vfpu[0x44 + i] = static_cast<float>(1u << i);
    if (rnd(25) == 0) ctx.vfpu[0x44 + rnd(10)] = 3.f;
    for (std::uint32_t i = 0; i < count + 4u; ++i)
        for (unsigned c = 0; c < 3; ++c) put(vertices + i * stride + c * 4u, wild ? odd_real() : real(80.f));
    if (rnd(4) == 0) for (unsigned k = 0; k < 10; ++k) {   // a vertex exactly on the plane
        const float *p = &ctx.vfpu[k * 4];
        ctx.vfpu[k * 4 + 3] = (lf(vertices) * p[0] + lf(vertices + 4u) * p[1]) + lf(vertices + 8u) * p[2];
    }
    const bool equal = compare("outcode", &outcode_block, ctx, t, outcode_model, spoil);
    if (spoil && equal) { ++failures; std::puts("a spoiled result was not noticed"); }
}

// ---- skinning
unsigned skin_model(AllegrexContext &ctx, std::uint32_t, AllegrexContext &after) {
    auto &r = ctx.gpr;
    unsigned steps = 0;
    for (; r[2] != after.gpr[2] && steps < 100000u; ++steps) {
        float w[4], m[4][4], n[3], normal[4], p[3];
        for (unsigned k = 0; k < 4; ++k) w[k] = static_cast<float>(get<std::uint8_t>(r[6] + k)) * 0x1.010102p-8f;
        for (unsigned i = 0; i < 4; ++i)
            for (unsigned j = 0; j < 4; ++j) {
                float s = 0;
                for (unsigned k = 0; k < 4; ++k) {
                    const float e = lf(r[11] + get<std::uint8_t>(r[7] + k) * 64u + i * 16u + j * 4u) * w[k];
                    s = k == 0 ? e : s + e;
                }
                m[i][j] = s;
            }
        for (unsigned k = 0; k < 3; ++k) n[k] = static_cast<float>(get<std::int8_t>(r[5] + k));
        for (unsigned k = 0; k < 3; ++k) p[k] = lf(r[5] + 4u + k * 4u);
        for (unsigned j = 0; j < 3; ++j) normal[j] = (m[0][j] * n[0] + m[1][j] * n[1]) + m[2][j] * n[2];
        normal[3] = w[3];
        for (unsigned j = 0; j < 4; ++j) {
            const float f = normal[j] * 16777216.f;
            put<std::uint8_t>(r[4] + j, static_cast<std::uint8_t>(static_cast<std::uint32_t>(std::isnan(f) ? 0 : trunc_w(f)) >> 24));
        }
        for (unsigned j = 0; j < 3; ++j) put(r[4] + 4u + j * 4u, ((m[0][j] * p[0] + m[1][j] * p[1]) + m[2][j] * p[2]) + m[3][j]);
        ++r[2]; r[4] += r[10]; r[5] += r[9]; r[6] += r[9]; r[7] += r[9];
    }
    return steps;
}

void skin_case(Tally &t) {
    AllegrexContext ctx{};
    auto &r = ctx.gpr;
    const std::uint32_t count = rnd(24), in = kRam + 0x40000u, palette = kRam + 0xB0000u, bones = 1u + rnd(64);
    r[29] = kRam + 0x1000u; r[8] = count; r[2] = rnd(2); r[9] = 24u + 4u * rnd(4); r[10] = 16u + 4u * rnd(4); r[11] = palette;
    r[4] = kRam + 0x90000u; r[5] = in; r[6] = in + 16u; r[7] = in + 20u;
    const bool wild = rnd(6) == 0;
    for (std::uint32_t i = 0; i < bones * 16u; ++i) put(palette + i * 4u, wild ? odd_real() : real(i % 16 >= 12 ? 50.f : 1.f));
    for (std::uint32_t i = 0; i < count + 2u; ++i) {
        const std::uint32_t v = in + i * r[9];
        put(v, rng());
        for (unsigned c = 0; c < 3; ++c) put(v + 4u + c * 4u, wild ? odd_real() : real(30.f));
        put(v + 16u, rnd(4) == 0 ? 0xFF000000u : rng());
        for (unsigned k = 0; k < 4; ++k) put<std::uint8_t>(v + 20u + k, static_cast<std::uint8_t>(rnd(bones)));
    }
    compare("skin", &skin_block, ctx, t, skin_model);
}

// ---- bone palette
unsigned palette_model(AllegrexContext &ctx, std::uint32_t, AllegrexContext &after) {
    auto &r = ctx.gpr;
    unsigned steps = 0;
    for (; r[6] != after.gpr[6] && steps < 100000u; ++steps) {
        float a[16], b[16], o[16];
        std::memcpy(a, mem(r[4]), 64);
        std::memcpy(b, mem(lw(r[16] + 8u) + r[5]), 64);
        std::uint32_t fa, fb;
        std::memcpy(&fa, &a[3], 4);
        std::memcpy(&fb, &b[3], 4);
        for (unsigned i = 0; i < 4; ++i) a[i * 4 + 3] = b[i * 4 + 3] = i == 3 ? 1.f : 0.f;
        for (unsigned i = 0; i < 4; ++i)
            for (unsigned j = 0; j < 4; ++j) o[i * 4 + j] = ((a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j]) + a[i * 4 + 2] * b[8 + j]) + a[i * 4 + 3] * b[12 + j];
        std::memcpy(mem(r[19]), o, 64);
        put(r[19] + 12u, fa & fb);
        ++r[6]; r[5] += 64u; r[4] += 64u; r[19] += 64u;
    }
    return steps;
}

void palette_case(Tally &t) {
    AllegrexContext ctx{};
    auto &r = ctx.gpr;
    const std::uint32_t count = rnd(40), a = kRam + 0x40000u, b = kRam + 0x60000u;
    r[29] = kRam + 0x1000u; r[16] = kRam + 0x2000u; r[4] = a; r[5] = 0u; r[6] = 0u;
    r[19] = rnd(3) == 0 ? a : kRam + 0x90000u;   // sometimes in place
    put(r[16] + 4u, count); put(r[16] + 8u, b);
    const bool wild = rnd(5) == 0;
    for (std::uint32_t i = 0; i < (count + 1u) * 16u; ++i) {
        put(a + i * 4u, wild ? odd_real() : real(3.f));
        put(b + i * 4u, wild ? odd_real() : real(3.f));
        if (i % 16 == 3) { put(a + i * 4u, rng()); put(b + i * 4u, rng()); }
    }
    compare("palette", &palette_block, ctx, t, palette_model);
}

// ---- sprites
unsigned sprites_model(AllegrexContext &ctx, std::uint32_t, AllegrexContext &after) {
    auto &r = ctx.gpr;
    unsigned steps = 0;
    for (; r[5] != after.gpr[5] && steps < 100000u; ++steps) {
        put<std::uint16_t>(r[17], static_cast<std::uint16_t>(trunc_w(lf(r[4]) * ctx.fpr[22])));
        put<std::uint16_t>(r[17] + 2u, static_cast<std::uint16_t>(trunc_w(lf(r[4] + 4u) * ctx.fpr[20])));
        put(r[17] + 4u, lw(r[4] + 8u));
        for (unsigned c = 0; c < 3; ++c) put<std::uint16_t>(r[17] + 8u + c * 2u, static_cast<std::uint16_t>(trunc_w(lf(r[4] + 12u + c * 4u))));
        ++r[5]; r[4] += 0x18u; r[17] += 0x10u;
    }
    return steps;
}

void sprites_case(Tally &t) {
    AllegrexContext ctx{};
    auto &r = ctx.gpr;
    const std::uint32_t count = rnd(30);
    r[29] = kRam + 0x1000u; r[16] = count; r[5] = rnd(2); r[4] = kRam + 0x40000u;
    r[17] = rnd(12) == 0 ? r[4] + 16u * rnd(8) : kRam + 0x90000u;
    ctx.fpr[22] = rnd(9) == 0 ? odd_real() : static_cast<float>(1u << rnd(10));
    ctx.fpr[20] = rnd(9) == 0 ? odd_real() : static_cast<float>(1u << rnd(10));
    for (std::uint32_t i = 0; i < (count + 1u) * 6u; ++i) put(r[4] + i * 4u, i % 6 == 2 ? real() : rnd(6) == 0 ? odd_real() * 1e8f : real(600.f));
    compare("sprites", &sprites_block, ctx, t, sprites_model);
}

// ---- collision
// Runs to a candidate or to the empty stack; returns the exit in `exit_taken`.
unsigned collision_run(AllegrexContext &ctx, std::uint32_t &exit_taken) {
    auto &r = ctx.gpr;
    const std::uint32_t sp = r[29], mesh = lw(sp + 0x364u);
    std::uint32_t entry = r[4];
    unsigned steps = 0;
    for (;;) {
        put(sp + 0x52Cu, entry);
        while (get<std::uint8_t>(lw(entry) + 1u) == 0xFFu) {
            ++steps;
            const std::uint32_t c = lw(mesh + 0x20u) + get<std::uint16_t>(lw(entry) + 2u) * 16u, k = get<std::uint8_t>(c) & 12u;
            const float d = lf(sp + 0x374u + k), o = lf(sp + 0x368u + k), e = lf(sp + 0x38Cu + k), inv = lf(sp + 0x380u + k);
            const float t0 = lf(entry + 4u), t1 = lf(entry + 8u), p1 = o + t1 * d, p0 = o + t0 * d;
            const float hi = lf(c + 12u) - e, lo = lf(c + 4u) + e;
            const bool up = !(d <= ctx.fpr[20]);
            const std::uint32_t first = up ? c : c + 8u, second = up ? c + 8u : c;   // "first" is met at the far end
            const bool only_first = up ? p1 < hi : !(p1 <= lo), only_second = up ? lo < p0 : !(hi <= p0);
            if (only_first) { put(entry, first); continue; }
            if (only_second) { put(entry, second); continue; }
            put(entry + 12u, first); put(entry + 16u, t0); put(entry + 20u, t1);
            if (up ? !(p1 <= lo) : p1 < hi) put(entry + 20u, t1 + inv * ((up ? lo : hi) - p1));
            put(entry, second);
            if (up ? !(hi <= p0) : lo < p0) put(entry + 4u, t0 + inv * ((up ? hi : lo) - p0));
            entry += 12u;
            put(sp + 0x52Cu, entry);
        }
        const std::uint32_t begin = get<std::uint16_t>(lw(entry) + 2u), end = begin + get<std::uint8_t>(lw(entry) + 1u);
        for (std::uint32_t i = begin; i < end; ++i) {
            ++steps;
            const std::uint32_t order = lw(mesh + 0x24u), number = order ? get<std::uint16_t>(order + i * 2u) : i;
            float v[3][3], d[3], s[3], e1[3], e2[3];
            for (unsigned a = 0; a < 3; ++a) for (unsigned c = 0; c < 3; ++c)
                v[a][c] = lf(r[17] + get<std::uint16_t>(r[22] + number * 8u + a * 2u) * 12u + c * 4u);
            for (unsigned c = 0; c < 3; ++c) { d[c] = lf(sp + 0x2Cu + c * 4u); s[c] = lf(sp + 0x20u + c * 4u) - v[0][c]; e1[c] = v[1][c] - v[0][c]; e2[c] = v[2][c] - v[0][c]; }
            const auto cross = [](const float *a, const float *b, float *o) { for (unsigned c = 0; c < 3; ++c) o[c] = a[(c + 1) % 3] * b[(c + 2) % 3] - a[(c + 2) % 3] * b[(c + 1) % 3]; };
            const auto dot = [](const float *a, const float *b) { return (a[0] * b[0] + a[1] * b[1]) + a[2] * b[2]; };
            float p[3], q[3];
            cross(d, e2, p);
            cross(s, e1, q);
            const float det = dot(e1, p), low = det * ctx.fpr[26], high = det - low, u = dot(s, p), w = dot(d, q), h = dot(e2, q);
            const bool facing = !(det <= ctx.fpr[24]), in_u = low <= u && !(high < u), in_v = low <= w && u + w <= high, in_h = !(h < low) && h <= high;
            if (facing && in_u && in_v && in_h) {
                r[16] = i; r[18] = end;
                exit_taken = aot::kNativeBlockResume + 1u;
                return steps;
            }
        }
        if (!(sp + 0x3A0u < entry)) {
            r[16] = end & 0xFFFFu; r[18] = end;
            exit_taken = aot::kNativeBlockResume + 2u;
            return steps;
        }
        entry -= 12u;
    }
}

unsigned collision_model(AllegrexContext &ctx, std::uint32_t result, AllegrexContext &after) {
    std::uint32_t exit_taken = 0;
    const unsigned steps = collision_run(ctx, exit_taken);
    if (result == aot::kNativeBlockResume) {   // handed back halfway: going on from there has to end in the same state
        std::vector<std::uint8_t> mine(mem(kRam), mem(kRam) + kWindow);
        std::memcpy(mem(kRam), g_copy.data(), kWindow);
        collision_run(after, result);
        std::memcpy(g_copy.data(), mem(kRam), kWindow);
        std::memcpy(mem(kRam), mine.data(), kWindow);
        after.gpr[4] = ctx.gpr[4];
    }
    if (exit_taken != result) { ++failures; std::printf("  collision: exit %u in the model, %u in the native code\n", exit_taken, result); }
    return steps;
}

void collision_case(Tally &t, unsigned (&results)[4]) {
    AllegrexContext ctx{};
    auto &r = ctx.gpr;
    const std::uint32_t sp = kRam + 0x1000u, mesh = kRam + 0x3000u, nodes = kRam + 0x40000u, order = kRam + 0x50000u, tris = kRam + 0x60000u,
                        verts = kRam + 0x90000u, root = kRam + 0x3100u;
    r[29] = sp; r[4] = sp + 0x3A0u; r[19] = sp + 0x380u; r[23] = 0xFFu; r[20] = mesh; r[22] = tris; r[17] = verts;
    put(sp + 0x364u, rnd(30) == 0 ? 0u : mesh);
    put(mesh + 0x20u, nodes); put(mesh + 0x24u, rnd(2) ? order : 0u);
    ctx.fpr[20] = 0.f; ctx.fpr[24] = 1e-8f; ctx.fpr[26] = -1e-5f;
    const unsigned vertex_count = 3u + rnd(60), triangle_count = 1u + rnd(80);
    for (std::uint32_t i = 0; i < vertex_count * 3u; ++i) put(verts + i * 4u, rnd(50) == 0 ? odd_real() : real(10.f));
    for (std::uint32_t i = 0; i < 1200u; ++i) {
        for (unsigned c = 0; c < 4; ++c) put<std::uint16_t>(tris + i * 8u + c * 2u, static_cast<std::uint16_t>(rnd(vertex_count)));
        put<std::uint16_t>(order + i * 2u, static_cast<std::uint16_t>(rnd(triangle_count)));
    }
    for (unsigned c = 0; c < 3; ++c) {
        const float o = real(12.f), d = rnd(8) == 0 ? 0.f : real(25.f), tolerance = std::fabs(o) * 1e-6f;
        put(sp + 0x20u + c * 4u, o); put(sp + 0x2Cu + c * 4u, d);
        put(sp + 0x368u + c * 4u, o); put(sp + 0x374u + c * 4u, d); put(sp + 0x380u + c * 4u, d == 0.f ? 0.f : 1.f / d); put(sp + 0x38Cu + c * 4u, tolerance);
    }
    // Nodes: { u8 axis * 4, u8 count or 0xFF, u16 first, float bound } in pairs; a random tree, now and then a chain (deep stack).
    const bool chain = rnd(12) == 0;
    std::uint32_t pairs = 0;
    const auto node = [&](auto &&self, std::uint32_t at_, unsigned depth) -> void {
        const bool leaf = depth == 0 || (!chain && rnd(3) == 0) || pairs >= 2000u;
        put<std::uint8_t>(at_ + 1u, leaf ? static_cast<std::uint8_t>(rnd(6)) : 0xFFu);
        if (leaf) { put<std::uint16_t>(at_ + 2u, static_cast<std::uint16_t>(rnd(triangle_count))); return; }
        const std::uint32_t mine = pairs++, c = nodes + mine * 16u;
        put<std::uint16_t>(at_ + 2u, static_cast<std::uint16_t>(mine));
        const float split = real(chain ? 1.f : 10.f), gap = chain ? -8.f : real(1.5f);
        const unsigned axis = rnd(3) * 4u;
        put<std::uint8_t>(c, static_cast<std::uint8_t>(axis | rnd(4))); put<std::uint8_t>(c + 8u, static_cast<std::uint8_t>(axis));
        put(c + 4u, split - gap); put(c + 12u, split + gap);
        const unsigned long_side = rnd(2);
        self(self, c + long_side * 8u, depth - 1u);
        self(self, c + (1u - long_side) * 8u, chain ? 0u : depth - 1u);
    };
    put(root, 0u);
    node(node, root, chain ? 60u : 1u + rnd(7));
    put(sp + 0x3A0u, root); put(sp + 0x3A4u, 0.f); put(sp + 0x3A8u, 1.f);
    std::uint32_t seen = 0;
    compare("collision", &collision_block, ctx, t, [&](AllegrexContext &c, std::uint32_t result, AllegrexContext &after) { seen = result; return collision_model(c, result, after); });
    ++results[seen];
}
} // namespace

int main(int argc, char **argv) {
    set_flush_to_zero();
    const unsigned cases = argc > 1 ? static_cast<unsigned>(std::atoi(argv[1])) : 1000u;
    rng.seed(argc > 2 ? static_cast<unsigned>(std::atoi(argv[2])) : 1u);
    std::vector<std::uint8_t> arena(0x04200000u + 4096u);
    g_ram = arena.data() + (4096u - reinterpret_cast<std::uintptr_t>(arena.data()) % 4096u) % 4096u;
    Tally outcode, skin, palette, sprites, collision;
    unsigned results[4] = {};
    for (unsigned i = 0; i < cases && failures < 10; ++i) {
        outcode_case(outcode);
        skin_case(skin);
        palette_case(palette);
        sprites_case(sprites);
        collision_case(collision, results);
    }
    outcode_case(outcode, /*spoil=*/true);
    const auto line = [](const char *name, const Tally &t) {
        std::printf("%-10s %6u handled %6u declined %8u iterations\n", name, t.handled, t.declined, t.steps);
        if (t.handled == 0u || t.declined == 0u) { std::printf("  %s: one of the outcomes never happened\n", name); ++failures; }
    };
    line("outcode", outcode); line("skin", skin); line("palette", palette); line("sprites", sprites); line("collision", collision);
    std::printf("collision results: %u resumed, %u candidates, %u empty\n", results[1], results[2], results[3]);
    if (results[1] == 0u || results[2] == 0u || results[3] == 0u) { std::puts("  collision: an exit was never taken"); ++failures; }
    std::puts(failures == 0 ? "native kernels: all ok" : "native kernels: FAILED");
    return failures != 0;
}
