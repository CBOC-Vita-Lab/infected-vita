#include "psp_livearea_autogen.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(PSP_LIVEAREA_WITH_ISO)
#include "kernel/iso_image.hpp"
#endif

#if defined(__vita__)
#include <psp2/appmgr.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/promoterutil.h>
#include <psp2/sysmodule.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wconversion"
#endif

#ifndef PSP_LIVEAREA_NO_STB_IMPL
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_ASSERT(x) ((void)(x))
#endif
#include "stb_image.h"

#ifndef PSP_LIVEAREA_NO_STBIW_IMPL
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ASSERT(x) ((void)(x))
#endif
#include "stb_image_write.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace psp_livearea {
namespace {

#if defined(PSP_LIVEAREA_WITH_ISO)
constexpr size_t kMaxDiscPngBytes = 2u * 1024u * 1024u;
#endif

struct ImageRgba {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> px;  // w * h * 4 (R, G, B, A)

    ImageRgba() = default;
    ImageRgba(int width, int height) : w(width), h(height), px(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0) {}
    bool empty() const { return w <= 0 || h <= 0 || px.empty(); }
    uint8_t* at(int x, int y) { return &px[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u]; }
    const uint8_t* at(int x, int y) const { return &px[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u]; }
};

inline uint8_t clamp_u8(double v) {
    if (v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return static_cast<uint8_t>(std::floor(v + 0.5));
}

inline uint8_t clamp_u8_int(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline int clamp_err(int e) {
    return e < -64 ? -64 : (e > 64 ? 64 : e);
}

void set_err(char* err, size_t cap, const char* msg) {
    if (err && cap > 0) std::snprintf(err, cap, "%s", msg ? msg : "unknown error");
}

bool decode_png(const uint8_t* data, size_t len, ImageRgba* out) {
    if (!data || len == 0 || !out) return false;
    int w = 0, h = 0, ch = 0;
    stbi_uc* dec = stbi_load_from_memory(data, static_cast<int>(len), &w, &h, &ch, 4);
    if (!dec || w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        if (dec) stbi_image_free(dec);
        return false;
    }
    *out = ImageRgba(w, h);
    std::memcpy(out->px.data(), dec, out->px.size());
    stbi_image_free(dec);
    return true;
}

// Premultiplied bilinear resize (matches builder/cmd/infected-build/livearea.go).
ImageRgba resize_stretch(const ImageRgba& src, int dst_w, int dst_h) {
    ImageRgba dst(dst_w, dst_h);
    if (src.empty() || dst_w <= 0 || dst_h <= 0) return dst;
    const int sw = src.w;
    const int sh = src.h;
    for (int y = 0; y < dst_h; ++y) {
        const double sy = (static_cast<double>(y) + 0.5) * static_cast<double>(sh) / static_cast<double>(dst_h) - 0.5;
        int y0 = static_cast<int>(std::floor(sy));
        double fy = sy - static_cast<double>(y0);
        if (y0 < 0) { y0 = 0; fy = 0.0; }
        int y1 = y0 + 1;
        if (y1 >= sh) y1 = sh - 1;
        if (y0 >= sh) y0 = sh - 1;

        for (int x = 0; x < dst_w; ++x) {
            const double sx = (static_cast<double>(x) + 0.5) * static_cast<double>(sw) / static_cast<double>(dst_w) - 0.5;
            int x0 = static_cast<int>(std::floor(sx));
            double fx = sx - static_cast<double>(x0);
            if (x0 < 0) { x0 = 0; fx = 0.0; }
            int x1 = x0 + 1;
            if (x1 >= sw) x1 = sw - 1;
            if (x0 >= sw) x0 = sw - 1;

            const uint8_t* c00 = src.at(x0, y0);
            const uint8_t* c10 = src.at(x1, y0);
            const uint8_t* c01 = src.at(x0, y1);
            const uint8_t* c11 = src.at(x1, y1);

            const double w00 = (1.0 - fx) * (1.0 - fy);
            const double w10 = fx * (1.0 - fy);
            const double w01 = (1.0 - fx) * fy;
            const double w11 = fx * fy;

            const double a = c00[3] * w00 + c10[3] * w10 + c01[3] * w01 + c11[3] * w11;
            uint8_t* d = dst.at(x, y);
            if (a < 1.0) {
                d[0] = d[1] = d[2] = d[3] = 0;
                continue;
            }
            const double r = (c00[0] * c00[3] * w00 + c10[0] * c10[3] * w10 +
                              c01[0] * c01[3] * w01 + c11[0] * c11[3] * w11) / a;
            const double g = (c00[1] * c00[3] * w00 + c10[1] * c10[3] * w10 +
                              c01[1] * c01[3] * w01 + c11[1] * c11[3] * w11) / a;
            const double b = (c00[2] * c00[3] * w00 + c10[2] * c10[3] * w10 +
                              c01[2] * c01[3] * w01 + c11[2] * c11[3] * w11) / a;
            d[0] = clamp_u8(r);
            d[1] = clamp_u8(g);
            d[2] = clamp_u8(b);
            d[3] = clamp_u8(a);
        }
    }
    return dst;
}

ImageRgba resize_cover(const ImageRgba& src, int dst_w, int dst_h) {
    const double scale = std::max(static_cast<double>(dst_w) / static_cast<double>(src.w),
                                  static_cast<double>(dst_h) / static_cast<double>(src.h));
    const int sw = std::max(dst_w, static_cast<int>(std::floor(src.w * scale + 0.5)));
    const int sh = std::max(dst_h, static_cast<int>(std::floor(src.h * scale + 0.5)));
    const ImageRgba big = resize_stretch(src, sw, sh);
    const int x0 = (sw - dst_w) / 2;
    const int y0 = (sh - dst_h) / 2;
    ImageRgba out(dst_w, dst_h);
    for (int y = 0; y < dst_h; ++y) {
        std::memcpy(out.at(0, y), big.at(x0, y0 + y), static_cast<size_t>(dst_w) * 4u);
    }
    return out;
}

ImageRgba resize_fit(const ImageRgba& src, int max_w, int max_h) {
    const double scale = std::min(static_cast<double>(max_w) / static_cast<double>(src.w),
                                  static_cast<double>(max_h) / static_cast<double>(src.h));
    const int nw = std::max(1, static_cast<int>(std::floor(src.w * scale + 0.5)));
    const int nh = std::max(1, static_cast<int>(std::floor(src.h * scale + 0.5)));
    return resize_stretch(src, nw, nh);
}

ImageRgba box_blur(const ImageRgba& src, int radius) {
    if (radius <= 0 || src.empty()) return src;
    const int w = src.w;
    const int h = src.h;
    ImageRgba tmp(w, h);
    ImageRgba out(w, h);

    for (int y = 0; y < h; ++y) {
        int sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
        for (int x = -radius; x < w + radius; ++x) {
            const int add_x = x + radius;
            if (add_x >= 0 && add_x < w) {
                const uint8_t* c = src.at(add_x, y);
                sr += c[0]; sg += c[1]; sb += c[2]; sa += c[3];
                ++cnt;
            }
            const int rem_x = x - radius - 1;
            if (rem_x >= 0 && rem_x < w) {
                const uint8_t* c = src.at(rem_x, y);
                sr -= c[0]; sg -= c[1]; sb -= c[2]; sa -= c[3];
                --cnt;
            }
            if (x >= 0 && x < w && cnt > 0) {
                uint8_t* d = tmp.at(x, y);
                d[0] = static_cast<uint8_t>(sr / cnt);
                d[1] = static_cast<uint8_t>(sg / cnt);
                d[2] = static_cast<uint8_t>(sb / cnt);
                d[3] = static_cast<uint8_t>(sa / cnt);
            }
        }
    }

    for (int x = 0; x < w; ++x) {
        int sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
        for (int y = -radius; y < h + radius; ++y) {
            const int add_y = y + radius;
            if (add_y >= 0 && add_y < h) {
                const uint8_t* c = tmp.at(x, add_y);
                sr += c[0]; sg += c[1]; sb += c[2]; sa += c[3];
                ++cnt;
            }
            const int rem_y = y - radius - 1;
            if (rem_y >= 0 && rem_y < h) {
                const uint8_t* c = tmp.at(x, rem_y);
                sr -= c[0]; sg -= c[1]; sb -= c[2]; sa -= c[3];
                --cnt;
            }
            if (y >= 0 && y < h && cnt > 0) {
                uint8_t* d = out.at(x, y);
                d[0] = static_cast<uint8_t>(sr / cnt);
                d[1] = static_cast<uint8_t>(sg / cnt);
                d[2] = static_cast<uint8_t>(sb / cnt);
                d[3] = static_cast<uint8_t>(sa / cnt);
            }
        }
    }
    return out;
}

void scale_brightness(ImageRgba& im, double factor) {
    for (size_t i = 0; i < im.px.size(); i += 4) {
        im.px[i + 0] = clamp_u8(im.px[i + 0] * factor);
        im.px[i + 1] = clamp_u8(im.px[i + 1] * factor);
        im.px[i + 2] = clamp_u8(im.px[i + 2] * factor);
        im.px[i + 3] = 255;
    }
}

void apply_radial_vignette(ImageRgba& im, double edge_b, double center_b) {
    const double cx = im.w * 0.5;
    const double cy = im.h * 0.5;
    const double max_r = std::hypot(cx, cy);
    if (max_r <= 0.0) return;
    for (int y = 0; y < im.h; ++y) {
        for (int x = 0; x < im.w; ++x) {
            double t = std::hypot(x - cx, y - cy) / max_r;
            if (t > 1.0) t = 1.0;
            const double f = center_b + (edge_b - center_b) * (t * t);
            uint8_t* c = im.at(x, y);
            c[0] = clamp_u8(c[0] * f);
            c[1] = clamp_u8(c[1] * f);
            c[2] = clamp_u8(c[2] * f);
            c[3] = 255;
        }
    }
}

void draw_soft_shadow(ImageRgba& dst, int x0, int y0, int rw, int rh, int pad, uint8_t max_alpha) {
    for (int y = y0 - pad; y < y0 + rh + pad; ++y) {
        if (y < 0 || y >= dst.h) continue;
        for (int x = x0 - pad; x < x0 + rw + pad; ++x) {
            if (x < 0 || x >= dst.w) continue;
            int dx = 0, dy = 0;
            if (x < x0) dx = x0 - x;
            else if (x >= x0 + rw) dx = x - (x0 + rw - 1);
            if (y < y0) dy = y0 - y;
            else if (y >= y0 + rh) dy = y - (y0 + rh - 1);
            const double d = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
            if (d > static_cast<double>(pad)) continue;
            const double a = (1.0 - d / static_cast<double>(pad + 1)) * (static_cast<double>(max_alpha) / 255.0);
            uint8_t* c = dst.at(x, y);
            c[0] = clamp_u8(c[0] * (1.0 - a));
            c[1] = clamp_u8(c[1] * (1.0 - a));
            c[2] = clamp_u8(c[2] * (1.0 - a));
        }
    }
}

void blit_over(ImageRgba& dst, const ImageRgba& fg, int ox, int oy) {
    for (int y = 0; y < fg.h; ++y) {
        const int dy = oy + y;
        if (dy < 0 || dy >= dst.h) continue;
        for (int x = 0; x < fg.w; ++x) {
            const int dx = ox + x;
            if (dx < 0 || dx >= dst.w) continue;
            const uint8_t* s = fg.at(x, y);
            const double a = s[3] / 255.0;
            if (a <= 0.0) continue;
            uint8_t* d = dst.at(dx, dy);
            d[0] = clamp_u8(d[0] * (1.0 - a) + s[0] * a);
            d[1] = clamp_u8(d[1] * (1.0 - a) + s[1] * a);
            d[2] = clamp_u8(d[2] * (1.0 - a) + s[2] * a);
            d[3] = 255;
        }
    }
}

void blit_feathered_circle(ImageRgba& dst, const ImageRgba& fg, int ox, int oy,
                           double cx, double cy, double max_r, double feather) {
    for (int y = 0; y < fg.h; ++y) {
        const int dy = oy + y;
        if (dy < 0 || dy >= dst.h) continue;
        for (int x = 0; x < fg.w; ++x) {
            const int dx = ox + x;
            if (dx < 0 || dx >= dst.w) continue;
            const double dist = std::hypot(dx + 0.5 - cx, dy + 0.5 - cy);
            if (dist > max_r) continue;
            const uint8_t* s = fg.at(x, y);
            double a = s[3] / 255.0;
            const double edge = static_cast<double>(std::min(std::min(x + 1, fg.w - x), std::min(y + 1, fg.h - y)));
            if (edge < feather) a *= edge / feather;
            if (a <= 0.0) continue;
            uint8_t* d = dst.at(dx, dy);
            d[0] = clamp_u8(d[0] * (1.0 - a) + s[0] * a);
            d[1] = clamp_u8(d[1] * (1.0 - a) + s[1] * a);
            d[2] = clamp_u8(d[2] * (1.0 - a) + s[2] * a);
            d[3] = 255;
        }
    }
}

double rounded_rect_sdf(double px, double py, double x0, double y0, double x1, double y1, double r) {
    const double cx = (x0 + x1) * 0.5;
    const double cy = (y0 + y1) * 0.5;
    const double hx = (x1 - x0) * 0.5 - r;
    const double hy = (y1 - y0) * 0.5 - r;
    const double dx = std::fabs(px - cx) - hx;
    const double dy = std::fabs(py - cy) - hy;
    const double ox = std::max(dx, 0.0);
    const double oy = std::max(dy, 0.0);
    return std::hypot(ox, oy) + std::min(std::max(dx, dy), 0.0) - r;
}

// ---------------------------------------------------------------------------------------------------- Composers

ImageRgba compose_icon0(const ImageRgba& icon) {
    constexpr int w = 128, h = 128;
    ImageRgba canvas = box_blur(resize_cover(icon, w, h), 5);
    apply_radial_vignette(canvas, 0.35, 0.90);

    // Fits inside r <= 54 px around (64, 64) so Vita's circular bubble mask never clips the title logo.
    const ImageRgba fg = resize_fit(icon, 92, 51);
    const int ox = (w - fg.w) / 2;
    const int oy = (h - fg.h) / 2;
    draw_soft_shadow(canvas, ox, oy, fg.w, fg.h, 5, 165);
    blit_feathered_circle(canvas, fg, ox, oy, 64.0, 64.0, 54.0, 3.0);
    return canvas;
}

ImageRgba compose_bg(const ImageRgba& pic1) {
    ImageRgba bg = resize_cover(pic1, 840, 500);
    scale_brightness(bg, 0.80);
    apply_radial_vignette(bg, 0.72, 1.0);
    return bg;
}

ImageRgba compose_logo0(const ImageRgba& icon) {
    constexpr int w = 438, h = 181;
    ImageRgba card = box_blur(resize_stretch(icon, w, h), 14);
    scale_brightness(card, 0.78);
    const ImageRgba fg = resize_fit(icon, 412, 164);
    const int ox = (w - fg.w) / 2;
    const int oy = (h - fg.h) / 2;
    draw_soft_shadow(card, ox, oy, fg.w, fg.h, 6, 170);
    blit_over(card, fg, ox, oy);
    return card;
}

ImageRgba compose_startup(const ImageRgba& icon, AccentRgb border) {
    constexpr int w = 280, h = 158;
    constexpr double margin = 3.0;
    constexpr double rad = 16.0;
    ImageRgba gate(w, h);
    const ImageRgba inner = resize_fit(icon, w - 16, h - 16);
    const int ix = (w - inner.w) / 2;
    const int iy = (h - inner.h) / 2;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double sd = rounded_rect_sdf(x + 0.5, y + 0.5, margin, margin, w - margin, h - margin, rad);
            if (sd > 1.5) continue;
            uint8_t alpha = 255;
            if (sd > -0.5) {
                double t = 1.0 - (sd + 0.5) / 2.0;
                if (t < 0.0) t = 0.0;
                if (t > 1.0) t = 1.0;
                alpha = clamp_u8(t * 255.0);
            }
            uint8_t r = 14, g = 14, b = 18;
            if (sd > -2.5 && sd <= 0.5) {
                r = border.r; g = border.g; b = border.b;
            } else if (x >= ix && x < ix + inner.w && y >= iy && y < iy + inner.h) {
                const uint8_t* p = inner.at(x - ix, y - iy);
                if (p[3] > 0) {
                    const double a = p[3] / 255.0;
                    r = clamp_u8(r * (1.0 - a) + p[0] * a);
                    g = clamp_u8(g * (1.0 - a) + p[1] * a);
                    b = clamp_u8(b * (1.0 - a) + p[2] * a);
                }
            }
            uint8_t* d = gate.at(x, y);
            d[0] = r; d[1] = g; d[2] = b; d[3] = alpha;
        }
    }
    return gate;
}

ImageRgba compose_pic0(const ImageRgba& pic1) {
    ImageRgba p = resize_cover(pic1, 960, 544);
    for (size_t i = 3; i < p.px.size(); i += 4) p.px[i] = 255;
    return p;
}

// ---------------------------------------------------------------------------------------------------- 8-bit Indexed PNG Encoder

struct HistBin {
    uint8_t r5 = 0, g5 = 0, b5 = 0;
    uint32_t count = 0;
    uint64_t sr = 0, sg = 0, sb = 0;
};

struct ColorBox {
    size_t start = 0, end = 0;
    uint8_t min_r = 31, max_r = 0;
    uint8_t min_g = 31, max_g = 0;
    uint8_t min_b = 31, max_b = 0;
    uint64_t total = 0;

    int longest_axis() const {
        const int dr = max_r - min_r;
        const int dg = max_g - min_g;
        const int db = max_b - min_b;
        if (dr >= dg && dr >= db) return 0;
        if (dg >= db) return 1;
        return 2;
    }
    uint64_t score() const {
        const int span = std::max(max_r - min_r, std::max(max_g - min_g, max_b - min_b));
        return span > 0 ? static_cast<uint64_t>(span) * total : static_cast<uint64_t>(end - start);
    }
};

void compute_bounds(const std::vector<HistBin>& hist, ColorBox& bx) {
    bx.min_r = bx.min_g = bx.min_b = 31;
    bx.max_r = bx.max_g = bx.max_b = 0;
    bx.total = 0;
    for (size_t i = bx.start; i < bx.end; ++i) {
        const auto& h = hist[i];
        bx.min_r = std::min(bx.min_r, h.r5); bx.max_r = std::max(bx.max_r, h.r5);
        bx.min_g = std::min(bx.min_g, h.g5); bx.max_g = std::max(bx.max_g, h.g5);
        bx.min_b = std::min(bx.min_b, h.b5); bx.max_b = std::max(bx.max_b, h.b5);
        bx.total += h.count;
    }
}

void build_median_cut(const ImageRgba& im, int max_colors, uint8_t min_alpha,
                      uint8_t out_pal[][3], int* out_count) {
    struct Acc { uint32_t cnt = 0; uint64_t sr = 0, sg = 0, sb = 0; };
    std::vector<Acc> grid(32768);
    const size_t npix = static_cast<size_t>(im.w) * static_cast<size_t>(im.h);
    for (size_t i = 0; i < npix; ++i) {
        const uint8_t a = im.px[4 * i + 3];
        if (a < min_alpha) continue;
        const uint8_t r = im.px[4 * i + 0];
        const uint8_t g = im.px[4 * i + 1];
        const uint8_t b = im.px[4 * i + 2];
        const size_t key = (static_cast<size_t>(r >> 3) << 10) | (static_cast<size_t>(g >> 3) << 5) | static_cast<size_t>(b >> 3);
        grid[key].cnt++;
        grid[key].sr += r;
        grid[key].sg += g;
        grid[key].sb += b;
    }
    std::vector<HistBin> hist;
    hist.reserve(2048);
    for (size_t k = 0; k < 32768; ++k) {
        if (!grid[k].cnt) continue;
        hist.push_back({static_cast<uint8_t>((k >> 10) & 31),
                        static_cast<uint8_t>((k >> 5) & 31),
                        static_cast<uint8_t>(k & 31),
                        grid[k].cnt, grid[k].sr, grid[k].sg, grid[k].sb});
    }
    grid.clear();
    grid.shrink_to_fit();

    std::vector<ColorBox> boxes;
    boxes.reserve(static_cast<size_t>(max_colors));
    if (!hist.empty()) {
        ColorBox root{0, hist.size()};
        compute_bounds(hist, root);
        boxes.push_back(root);
        while (static_cast<int>(boxes.size()) < max_colors) {
            int best = -1;
            uint64_t best_score = 0;
            for (size_t i = 0; i < boxes.size(); ++i) {
                if (boxes[i].end - boxes[i].start < 2) continue;
                const uint64_t sc = boxes[i].score();
                if (sc > best_score) { best_score = sc; best = static_cast<int>(i); }
            }
            if (best < 0) break;
            const ColorBox bx = boxes[best];
            const int axis = bx.longest_axis();
            std::sort(hist.begin() + static_cast<ptrdiff_t>(bx.start),
                      hist.begin() + static_cast<ptrdiff_t>(bx.end),
                      [axis](const HistBin& a, const HistBin& b) {
                          if (axis == 0) return a.r5 < b.r5;
                          if (axis == 1) return a.g5 < b.g5;
                          return a.b5 < b.b5;
                      });
            const uint64_t half = bx.total / 2;
            uint64_t acc = 0;
            size_t mid = bx.start + 1;
            for (size_t i = bx.start; i + 1 < bx.end; ++i) {
                acc += hist[i].count;
                mid = i + 1;
                if (acc >= half) break;
            }
            ColorBox left{bx.start, mid};
            ColorBox right{mid, bx.end};
            compute_bounds(hist, left);
            compute_bounds(hist, right);
            boxes[best] = left;
            boxes.push_back(right);
        }
    }

    int n = 0;
    for (const auto& bx : boxes) {
        uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
        for (size_t k = bx.start; k < bx.end; ++k) {
            sr += hist[k].sr; sg += hist[k].sg; sb += hist[k].sb; cnt += hist[k].count;
        }
        if (cnt > 0) {
            out_pal[n][0] = clamp_u8_int(static_cast<int>((sr + cnt / 2) / cnt));
            out_pal[n][1] = clamp_u8_int(static_cast<int>((sg + cnt / 2) / cnt));
            out_pal[n][2] = clamp_u8_int(static_cast<int>((sb + cnt / 2) / cnt));
        } else {
            out_pal[n][0] = out_pal[n][1] = out_pal[n][2] = 0;
        }
        ++n;
    }
    if (n == 0) {
        out_pal[0][0] = out_pal[0][1] = out_pal[0][2] = 0;
        n = 1;
    }
    *out_count = n;
}

void append_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void append_png_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    append_be32(out, static_cast<uint32_t>(len));
    const size_t crc_start = out.size();
    out.insert(out.end(), reinterpret_cast<const uint8_t*>(type), reinterpret_cast<const uint8_t*>(type) + 4);
    if (len > 0 && data) out.insert(out.end(), data, data + len);
    const uint32_t c = crc32(out.data() + crc_start, 4 + len);
    append_be32(out, c);
}

bool write_indexed_png_chunks(int w, int h,
                              const uint8_t pal[][3], int pal_count,
                              const uint8_t* trns, size_t trns_len,
                              const std::vector<uint8_t>& raw_scanlines,
                              std::vector<uint8_t>& out_png) {
    out_png.clear();
    int zlen = 0;
    unsigned char* zbuf = stbi_zlib_compress(const_cast<unsigned char*>(raw_scanlines.data()),
                                             static_cast<int>(raw_scanlines.size()), &zlen, 1);
    if (!zbuf || zlen <= 0) {
        if (zbuf) STBIW_FREE(zbuf);
        return false;
    }

    static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    out_png.reserve(static_cast<size_t>(zlen) + 1024);
    out_png.insert(out_png.end(), kSig, kSig + 8);

    const uint8_t ihdr[13] = {
        static_cast<uint8_t>((w >> 24) & 0xFF), static_cast<uint8_t>((w >> 16) & 0xFF),
        static_cast<uint8_t>((w >> 8) & 0xFF),  static_cast<uint8_t>(w & 0xFF),
        static_cast<uint8_t>((h >> 24) & 0xFF), static_cast<uint8_t>((h >> 16) & 0xFF),
        static_cast<uint8_t>((h >> 8) & 0xFF),  static_cast<uint8_t>(h & 0xFF),
        8,  // bit-depth 8 (strictly required by Vita SceShell)
        3,  // color-type 3 = indexed palette
        0, 0, 0
    };
    append_png_chunk(out_png, "IHDR", ihdr, 13);
    append_png_chunk(out_png, "PLTE", &pal[0][0], static_cast<size_t>(pal_count) * 3u);
    if (trns && trns_len > 0) {
        append_png_chunk(out_png, "tRNS", trns, trns_len);
    }
    append_png_chunk(out_png, "IDAT", zbuf, static_cast<size_t>(zlen));
    STBIW_FREE(zbuf);
    append_png_chunk(out_png, "IEND", nullptr, 0);
    return true;
}

bool encode_opaque_indexed_png(const ImageRgba& im, std::vector<uint8_t>& out_png) {
    if (im.empty()) return false;
    uint8_t pal[256][3] = {};
    int n_pal = 0;
    build_median_cut(im, 256, 0, pal, &n_pal);
    while (n_pal < 17) {
        pal[n_pal][0] = pal[n_pal][1] = pal[n_pal][2] = 0;
        ++n_pal;
    }

    std::vector<int16_t> lut(32768, -1);
    auto nearest = [&](int r, int g, int b) -> uint8_t {
        r = std::max(0, std::min(255, r));
        g = std::max(0, std::min(255, g));
        b = std::max(0, std::min(255, b));
        const size_t key = (static_cast<size_t>(r >> 3) << 10) | (static_cast<size_t>(g >> 3) << 5) | static_cast<size_t>(b >> 3);
        if (lut[key] >= 0) return static_cast<uint8_t>(lut[key]);
        int best = 0, best_d = 0x7FFFFFFF;
        for (int i = 0; i < n_pal; ++i) {
            const int dr = r - pal[i][0];
            const int dg = g - pal[i][1];
            const int db = b - pal[i][2];
            const int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
            if (d < best_d) { best_d = d; best = i; if (d == 0) break; }
        }
        lut[key] = static_cast<int16_t>(best);
        return static_cast<uint8_t>(best);
    };

    const int w = im.w, h = im.h;
    std::vector<uint8_t> raw(static_cast<size_t>(h) * static_cast<size_t>(w + 1));
    std::vector<int16_t> err_cur(static_cast<size_t>(w + 2) * 3u, 0);
    std::vector<int16_t> err_nxt(static_cast<size_t>(w + 2) * 3u, 0);

    for (int y = 0; y < h; ++y) {
        std::fill(err_nxt.begin(), err_nxt.end(), 0);
        uint8_t* dst = raw.data() + static_cast<size_t>(y) * static_cast<size_t>(w + 1);
        dst[0] = 0;  // PNG filter None
        for (int x = 0; x < w; ++x) {
            const uint8_t* c = im.at(x, y);
            const int r = c[0] + (err_cur[(x + 1) * 3 + 0] >> 4);
            const int g = c[1] + (err_cur[(x + 1) * 3 + 1] >> 4);
            const int b = c[2] + (err_cur[(x + 1) * 3 + 2] >> 4);
            const uint8_t idx = nearest(r, g, b);
            dst[1 + x] = idx;
            const int er = clamp_err(r - pal[idx][0]);
            const int eg = clamp_err(g - pal[idx][1]);
            const int eb = clamp_err(b - pal[idx][2]);
            err_cur[(x + 2) * 3 + 0] += static_cast<int16_t>(er * 7);
            err_cur[(x + 2) * 3 + 1] += static_cast<int16_t>(eg * 7);
            err_cur[(x + 2) * 3 + 2] += static_cast<int16_t>(eb * 7);
            err_nxt[(x + 0) * 3 + 0] += static_cast<int16_t>(er * 3);
            err_nxt[(x + 0) * 3 + 1] += static_cast<int16_t>(eg * 3);
            err_nxt[(x + 0) * 3 + 2] += static_cast<int16_t>(eb * 3);
            err_nxt[(x + 1) * 3 + 0] += static_cast<int16_t>(er * 5);
            err_nxt[(x + 1) * 3 + 1] += static_cast<int16_t>(eg * 5);
            err_nxt[(x + 1) * 3 + 2] += static_cast<int16_t>(eb * 5);
            err_nxt[(x + 2) * 3 + 0] += static_cast<int16_t>(er * 1);
            err_nxt[(x + 2) * 3 + 1] += static_cast<int16_t>(eg * 1);
            err_nxt[(x + 2) * 3 + 2] += static_cast<int16_t>(eb * 1);
        }
        err_cur.swap(err_nxt);
    }

    return write_indexed_png_chunks(w, h, pal, n_pal, nullptr, 0, raw, out_png);
}

bool encode_startup_alpha_indexed_png(const ImageRgba& im, AccentRgb border, std::vector<uint8_t>& out_png) {
    if (im.empty()) return false;
    uint8_t pal[256][3] = {};
    uint8_t trns[8] = {};
    // Index 0 = fully transparent; indices 1..7 = antialiased gate border alpha ramp; 8..255 = opaque median-cut colors.
    pal[0][0] = pal[0][1] = pal[0][2] = 0;
    trns[0] = 0;
    for (int i = 1; i <= 7; ++i) {
        pal[i][0] = border.r;
        pal[i][1] = border.g;
        pal[i][2] = border.b;
        trns[i] = static_cast<uint8_t>(i * 32);
    }
    int opaque_n = 0;
    build_median_cut(im, 248, 224, &pal[8], &opaque_n);
    int n_pal = 8 + opaque_n;
    while (n_pal < 17) {
        pal[n_pal][0] = pal[n_pal][1] = pal[n_pal][2] = 0;
        ++n_pal;
    }

    std::vector<int16_t> lut(32768, -1);
    auto nearest_opaque = [&](int r, int g, int b) -> uint8_t {
        r = std::max(0, std::min(255, r));
        g = std::max(0, std::min(255, g));
        b = std::max(0, std::min(255, b));
        const size_t key = (static_cast<size_t>(r >> 3) << 10) | (static_cast<size_t>(g >> 3) << 5) | static_cast<size_t>(b >> 3);
        if (lut[key] >= 0) return static_cast<uint8_t>(lut[key]);
        int best = 8, best_d = 0x7FFFFFFF;
        for (int i = 8; i < n_pal; ++i) {
            const int dr = r - pal[i][0];
            const int dg = g - pal[i][1];
            const int db = b - pal[i][2];
            const int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
            if (d < best_d) { best_d = d; best = i; if (d == 0) break; }
        }
        lut[key] = static_cast<int16_t>(best);
        return static_cast<uint8_t>(best);
    };

    const int w = im.w, h = im.h;
    std::vector<uint8_t> raw(static_cast<size_t>(h) * static_cast<size_t>(w + 1));
    for (int y = 0; y < h; ++y) {
        uint8_t* dst = raw.data() + static_cast<size_t>(y) * static_cast<size_t>(w + 1);
        dst[0] = 0;
        for (int x = 0; x < w; ++x) {
            const uint8_t* c = im.at(x, y);
            if (c[3] < 16) {
                dst[1 + x] = 0;
            } else if (c[3] < 240) {
                int step = (static_cast<int>(c[3]) + 16) / 32;
                if (step < 1) step = 1;
                if (step > 7) step = 7;
                dst[1 + x] = static_cast<uint8_t>(step);
            } else {
                dst[1 + x] = nearest_opaque(c[0], c[1], c[2]);
            }
        }
    }

    return write_indexed_png_chunks(w, h, pal, n_pal, trns, sizeof(trns), raw, out_png);
}

std::string make_template_xml(int content_rev) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<livearea style=\"psmobile\" format-ver=\"01.00\" content-rev=\"%d\">\n"
        "\t<livearea-background>\n"
        "\t\t<image>bg.png</image>\n"
        "\t</livearea-background>\n"
        "\t<gate>\n"
        "\t\t<startup-image>startup.png</startup-image>\n"
        "\t</gate>\n"
        "\t<frame id=\"frame1\">\n"
        "\t\t<liveitem>\n"
        "\t\t\t<image>logo0.png</image>\n"
        "\t\t</liveitem>\n"
        "\t</frame>\n"
        "</livearea>\n",
        content_rev > 0 ? content_rev : 1);
    return std::string(buf);
}

#if defined(PSP_LIVEAREA_WITH_ISO)
bool read_iso_png(portablekit::IsoImage& iso, const char* path, std::vector<uint8_t>* out) {
    out->clear();
    const auto entry = iso.find(path);
    if (!entry || entry->directory || entry->size == 0 || entry->size > kMaxDiscPngBytes) return false;
    out->resize(entry->size);
    const size_t got = iso.read(static_cast<uint64_t>(entry->lba) * portablekit::IsoImage::kSectorSize,
                                {out->data(), out->size()});
    if (got != out->size()) {
        out->clear();
        return false;
    }
    return true;
}
#endif

#if defined(__vita__) && defined(PSP_LIVEAREA_WITH_ISO)

void log_line(const ApplyOptions& opts, const char* fmt, ...) {
    if (!opts.log_fn) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    opts.log_fn(buf);
}

bool valid_title_id(const char* id) {
    if (!id || std::strlen(id) != 9) return false;
    for (int i = 0; i < 9; ++i) {
        const unsigned char c = static_cast<unsigned char>(id[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

void ensure_dir_tree(const char* path) {
    char tmp[256];
    std::snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            const size_t n = std::strlen(tmp);
            if (n > 0 && tmp[n - 1] != ':') sceIoMkdir(tmp, 0777);
            *p = '/';
        }
    }
    const size_t n = std::strlen(tmp);
    if (n > 0 && tmp[n - 1] != ':') sceIoMkdir(tmp, 0777);
}

bool file_exists_vita(const char* path) {
    SceIoStat st{};
    return sceIoGetstat(path, &st) >= 0 && SCE_S_ISREG(st.st_mode);
}

bool read_file_vita(const char* path, std::vector<uint8_t>& out, size_t max_bytes = 2u * 1024u * 1024u) {
    out.clear();
    SceIoStat st{};
    if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(max_bytes)) {
        return false;
    }
    const size_t total = static_cast<size_t>(st.st_size);
    out.resize(total);
    if (total == 0) return true;
    const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) { out.clear(); return false; }
    size_t got = 0;
    while (got < total) {
        const size_t chunk = (total - got) > 65536u ? 65536u : (total - got);
        const int n = sceIoRead(fd, out.data() + got, static_cast<SceSize>(chunk));
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    sceIoClose(fd);
    if (got != total) { out.clear(); return false; }
    return true;
}

bool atomic_write_vita(const char* path, const uint8_t* data, size_t len) {
    if (!path || !data || len == 0) return false;
    std::string tmp = std::string(path) + ".tmp";
    const SceUID fd = sceIoOpen(tmp.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return false;
    size_t done = 0;
    bool ok = true;
    while (done < len) {
        const size_t chunk = (len - done) > 65536u ? 65536u : (len - done);
        const int w = sceIoWrite(fd, data + done, static_cast<SceSize>(chunk));
        if (w != static_cast<int>(chunk)) { ok = false; break; }
        done += static_cast<size_t>(w);
    }
    if (sceIoClose(fd) < 0) ok = false;
    if (ok) {
        if (sceIoRename(tmp.c_str(), path) < 0) {
            sceIoRemove(path);
            if (sceIoRename(tmp.c_str(), path) < 0) ok = false;
        }
    }
    if (!ok) sceIoRemove(tmp.c_str());
    return ok;
}

void remove_dir_tree_vita(const char* dir) {
    const SceUID d = sceIoDopen(dir);
    if (d < 0) return;
    SceIoDirent ent{};
    while (sceIoDread(d, &ent) > 0) {
        if (std::strcmp(ent.d_name, ".") != 0 && std::strcmp(ent.d_name, "..") != 0) {
            const std::string child = std::string(dir) + "/" + ent.d_name;
            if (SCE_S_ISDIR(ent.d_stat.st_mode)) remove_dir_tree_vita(child.c_str());
            else sceIoRemove(child.c_str());
        }
        std::memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(d);
    sceIoRmdir(dir);
}

struct Stamp {
    bool valid = false;
    uint32_t ver = 0;
    char title_id[16] = {};
    uint32_t iso_crc = 0;
    uint32_t icon_crc = 0;
};

Stamp read_stamp_vita(const char* path) {
    Stamp st;
    std::vector<uint8_t> raw;
    if (!read_file_vita(path, raw, 512)) return st;
    std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    unsigned ver = 0, iso_c = 0, icon_c = 0;
    if (std::sscanf(s.c_str(), "PSPLA_V%u %15s %x %x", &ver, st.title_id, &iso_c, &icon_c) == 4) {
        st.valid = true;
        st.ver = ver;
        st.iso_crc = iso_c;
        st.icon_crc = icon_c;
    }
    return st;
}

int invoke_promoter_la(const char* title_id, const char* path) {
    ScePromoterUtilityLAUpdate args{};
    std::snprintf(args.titleid, sizeof(args.titleid), "%s", title_id);
    std::snprintf(args.path, sizeof(args.path), "%s", path);
    int upd = scePromoterUtilityUpdateLiveArea(&args);
    if (upd == 0) {
        int state = 1;
        for (int i = 0; i < 100 && state != 0; ++i) {
            if (scePromoterUtilityGetState(&state) < 0) break;
            if (state != 0) sceKernelDelayThread(50000);
        }
        int res = 0;
        if (scePromoterUtilityGetResult(&res) == 0 && res < 0) upd = res;
    }
    return upd;
}

int try_promoter_refresh(const char* title_id, const char* stage_dir, const char* contents_dir) {
    unsigned paf_args[] = {0x180000u, 0xffffffffu, 0xffffffffu, 1u, 0xffffffffu, 0xffffffffu};
    int paf_res = -1;
    SceSysmoduleOpt opt = {sizeof(SceSysmoduleOpt), &paf_res, {-1, -1}};
    const int paf = sceSysmoduleLoadModuleInternalWithArg(SCE_SYSMODULE_INTERNAL_PAF, sizeof(paf_args), paf_args, &opt);
    const int mod = paf >= 0 ? sceSysmoduleLoadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL) : -1;
    const int init = mod >= 0 ? scePromoterUtilityInit() : -1;
    int upd = -1;
    if (init >= 0) {
        upd = invoke_promoter_la(title_id, stage_dir);
        if (upd < 0 && contents_dir && *contents_dir) {
            const int upd2 = invoke_promoter_la(title_id, contents_dir);
            if (upd2 == 0) upd = 0;
        }
        scePromoterUtilityExit();
    }
    if (mod >= 0) sceSysmoduleUnloadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL);
    if (paf >= 0) {
        SceSysmoduleOpt uopt{};
        sceSysmoduleUnloadModuleInternalWithArg(SCE_SYSMODULE_INTERNAL_PAF, 0, nullptr, &uopt);
    }
    return upd;
}

int write_asset_set_vita(const char* root_dir, const BuiltAssets& art) {
    char la_dir[200], p[240];
    std::snprintf(la_dir, sizeof(la_dir), "%s/livearea/contents", root_dir);
    ensure_dir_tree(la_dir);
    int ok = 0;
    std::snprintf(p, sizeof(p), "%s/icon0.png", root_dir);
    if (atomic_write_vita(p, art.icon0_png.data(), art.icon0_png.size())) ++ok;
    std::snprintf(p, sizeof(p), "%s/pic0.png", root_dir);
    if (atomic_write_vita(p, art.pic0_png.data(), art.pic0_png.size())) ++ok;
    std::snprintf(p, sizeof(p), "%s/bg.png", la_dir);
    if (atomic_write_vita(p, art.bg_png.data(), art.bg_png.size())) ++ok;
    std::snprintf(p, sizeof(p), "%s/logo0.png", la_dir);
    if (atomic_write_vita(p, art.logo0_png.data(), art.logo0_png.size())) ++ok;
    std::snprintf(p, sizeof(p), "%s/startup.png", la_dir);
    if (atomic_write_vita(p, art.startup_png.data(), art.startup_png.size())) ++ok;
    std::snprintf(p, sizeof(p), "%s/template.xml", la_dir);
    if (atomic_write_vita(p, reinterpret_cast<const uint8_t*>(art.template_xml.data()), art.template_xml.size())) ++ok;
    return ok;
}

#endif  // __vita__ && PSP_LIVEAREA_WITH_ISO

}  // namespace

uint32_t crc32(const void* data, size_t len, uint32_t seed) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = ~seed;
    for (size_t i = 0; i < len; ++i) c = table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}

std::string bump_template_content_rev(const std::string& xml) {
    std::string out = xml;
    const std::string key = "content-rev=\"";
    const size_t pos = out.find(key);
    if (pos != std::string::npos) {
        const size_t start = pos + key.size();
        const size_t end = out.find('"', start);
        if (end != std::string::npos && end > start && (end - start) < 8) {
            const int rev = std::atoi(out.substr(start, end - start).c_str());
            if (rev > 0 && rev < 9999) {
                char num[16];
                std::snprintf(num, sizeof(num), "%d", rev + 1);
                out.replace(start, end - start, num);
            }
        }
    }
    return out;
}

bool build_from_png_bytes(const uint8_t* icon0_png, size_t icon0_len,
                          const uint8_t* pic1_png, size_t pic1_len,
                          const uint8_t* pic0_png, size_t pic0_len,
                          BuiltAssets* out,
                          char* err, size_t err_cap,
                          const ComposeOptions& opts) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!out) { set_err(err, err_cap, "null output"); return false; }
    *out = BuiltAssets{};

    ImageRgba icon, pic1, pic0;
    const bool has_icon = decode_png(icon0_png, icon0_len, &icon);
    const bool has_pic1 = decode_png(pic1_png, pic1_len, &pic1);
    const bool has_pic0 = decode_png(pic0_png, pic0_len, &pic0);

    if (!has_icon && !has_pic1 && !has_pic0) {
        set_err(err, err_cap, "no decodable PSP_GAME/ICON0.PNG, PIC1.PNG, or PIC0.PNG");
        return false;
    }

    const ImageRgba& icon_src = has_icon ? icon : (has_pic0 ? pic0 : pic1);
    const ImageRgba& bg_src = has_pic1 ? pic1 : (has_pic0 ? pic0 : icon);

    // Generate & encode one asset at a time to keep peak Vita RAM under ~5 MiB.
    if (!encode_opaque_indexed_png(compose_icon0(icon_src), out->icon0_png)) {
        set_err(err, err_cap, "failed to encode icon0.png");
        return false;
    }
    if (!encode_startup_alpha_indexed_png(compose_startup(icon_src, opts.gate_border), opts.gate_border, out->startup_png)) {
        set_err(err, err_cap, "failed to encode startup.png");
        return false;
    }
    if (!encode_opaque_indexed_png(compose_logo0(icon_src), out->logo0_png)) {
        set_err(err, err_cap, "failed to encode logo0.png");
        return false;
    }
    if (!encode_opaque_indexed_png(compose_bg(bg_src), out->bg_png)) {
        set_err(err, err_cap, "failed to encode bg.png");
        return false;
    }
    if (!encode_opaque_indexed_png(compose_pic0(bg_src), out->pic0_png)) {
        set_err(err, err_cap, "failed to encode pic0.png");
        return false;
    }
    out->template_xml = make_template_xml(opts.content_rev);
    return true;
}

#if defined(PSP_LIVEAREA_WITH_ISO)
bool build_from_iso(portablekit::IsoImage& iso,
                    BuiltAssets* out,
                    uint32_t* out_source_crc,
                    char* err, size_t err_cap,
                    const ComposeOptions& opts) {
    std::vector<uint8_t> icon0, pic1, pic0;
    try {
        read_iso_png(iso, "PSP_GAME/ICON0.PNG", &icon0);
        read_iso_png(iso, "PSP_GAME/PIC1.PNG", &pic1);
        read_iso_png(iso, "PSP_GAME/PIC0.PNG", &pic0);
    } catch (const std::exception& e) {
        set_err(err, err_cap, e.what());
        return false;
    }
    if (out_source_crc) {
        uint32_t c = crc32(icon0.data(), icon0.size(), 0);
        c = crc32(pic1.data(), pic1.size(), c);
        c = crc32(pic0.data(), pic0.size(), c);
        *out_source_crc = c;
    }
    return build_from_png_bytes(icon0.data(), icon0.size(),
                                pic1.data(), pic1.size(),
                                pic0.data(), pic0.size(),
                                out, err, err_cap, opts);
}

bool build_from_iso(const char* iso_path,
                    BuiltAssets* out,
                    uint32_t* out_source_crc,
                    char* err, size_t err_cap,
                    const ComposeOptions& opts) {
    if (!iso_path || !*iso_path) { set_err(err, err_cap, "empty ISO path"); return false; }
    try {
        portablekit::IsoImage iso{std::filesystem::path(iso_path)};
        return build_from_iso(iso, out, out_source_crc, err, err_cap, opts);
    } catch (const std::exception& e) {
        set_err(err, err_cap, e.what());
        return false;
    }
}
#endif

#if defined(__vita__) && defined(PSP_LIVEAREA_WITH_ISO)
ApplyResult apply_from_iso_if_needed(const char* iso_path,
                                     const ApplyOptions& opts,
                                     portablekit::IsoImage* preopened_iso) {
    ApplyResult res;
    if (!opts.enabled || (!preopened_iso && (!iso_path || !*iso_path))) return res;
    if (opts.cancel && *opts.cancel) return res;

    char title_id[32] = {};
    if (sceAppMgrAppParamGetString(0, 12, title_id, sizeof(title_id)) < 0 || !valid_title_id(title_id)) {
        std::snprintf(title_id, sizeof(title_id), "%s",
                      (opts.fallback_title_id && valid_title_id(opts.fallback_title_id)) ? opts.fallback_title_id : "PSPG00001");
    }

    char meta_root[128], meta_icon[160], meta_bg[180], stamp_path[200];
    std::snprintf(meta_root, sizeof(meta_root), "ur0:appmeta/%s", title_id);
    std::snprintf(meta_icon, sizeof(meta_icon), "%s/icon0.png", meta_root);
    std::snprintf(meta_bg, sizeof(meta_bg), "%s/livearea/contents/bg.png", meta_root);
    std::snprintf(stamp_path, sizeof(stamp_path), "%s/art/livearea_autogen.stamp",
                  opts.data_dir ? opts.data_dir : "ux0:data/pspgame");

    std::vector<uint8_t> shipped_icon, cur_icon;
    const bool has_shipped = read_file_vita("app0:sce_sys/icon0.png", shipped_icon, 512u * 1024u);
    const uint32_t shipped_crc = has_shipped ? crc32(shipped_icon.data(), shipped_icon.size()) : 0u;
    const Stamp prev = read_stamp_vita(stamp_path);

    if (!opts.force && read_file_vita(meta_icon, cur_icon, 512u * 1024u)) {
        const uint32_t cur_crc = crc32(cur_icon.data(), cur_icon.size());
        const bool is_generic = has_shipped && cur_icon.size() == shipped_icon.size() && cur_crc == shipped_crc;
        if (!is_generic) {
            if (!prev.valid || prev.icon_crc != cur_crc) {
                res.skipped_custom = true;
                log_line(opts, "[livearea] preserving custom user bubble art for %s", title_id);
                return res;
            }
            if (prev.ver == kFormatVersion && std::strcmp(prev.title_id, title_id) == 0 && file_exists_vita(meta_bg)) {
                res.skipped_uptodate = true;
                return res;
            }
        }
    }

    res.ran = true;
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);

    BuiltAssets art;
    uint32_t iso_crc = 0;
    char err[128] = {};
    const bool built = preopened_iso
        ? build_from_iso(*preopened_iso, &art, &iso_crc, err, sizeof(err), opts.compose)
        : build_from_iso(iso_path, &art, &iso_crc, err, sizeof(err), opts.compose);
    if (!built) {
        log_line(opts, "[livearea] autogen skipped for %s: %s", title_id, err[0] ? err : "build failed");
        return res;
    }
    if (opts.cancel && *opts.cancel) return res;
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);

    // 1. Write atomically to ur0:appmeta/<TITLE_ID>/ (active SceShell cache)
    res.meta_written = write_asset_set_vita(meta_root, art);

    // 2. Also update ux0:app/<TITLE_ID>/sce_sys/ (survives VitaShell Refresh LiveArea)
    char app_sys[128];
    std::snprintf(app_sys, sizeof(app_sys), "ux0:app/%s/sce_sys", title_id);
    res.app_written = write_asset_set_vita(app_sys, art);

    // 3. Notify ScePromoterUtil with bumped content-rev so LiveArea updates immediately
    char stage[200], stage_c[240], p[256];
    std::snprintf(stage, sizeof(stage), "%s/art/la_stage", opts.data_dir ? opts.data_dir : "ux0:data/pspgame");
    std::snprintf(stage_c, sizeof(stage_c), "%s/livearea/contents", stage);
    ensure_dir_tree(stage_c);

    std::string bumped = bump_template_content_rev(art.template_xml);
    bool staged = true;
    std::snprintf(p, sizeof(p), "%s/template.xml", stage_c);
    staged = staged && atomic_write_vita(p, reinterpret_cast<const uint8_t*>(bumped.data()), bumped.size());
    std::snprintf(p, sizeof(p), "%s/bg.png", stage_c);
    staged = staged && atomic_write_vita(p, art.bg_png.data(), art.bg_png.size());
    std::snprintf(p, sizeof(p), "%s/logo0.png", stage_c);
    staged = staged && atomic_write_vita(p, art.logo0_png.data(), art.logo0_png.size());
    std::snprintf(p, sizeof(p), "%s/startup.png", stage_c);
    staged = staged && atomic_write_vita(p, art.startup_png.data(), art.startup_png.size());

    if (staged && !(opts.cancel && *opts.cancel)) {
        res.promoter_rc = try_promoter_refresh(title_id, stage, stage_c);
    }
    remove_dir_tree_vita(stage);

    // Ensure ur0:appmeta still holds all 6 generated files after Promoter runs.
    if (res.promoter_rc == 0) {
        art.template_xml = bumped;
        res.meta_written = write_asset_set_vita(meta_root, art);
    }

    res.elapsed_ms = static_cast<unsigned>((sceKernelGetProcessTimeWide() - t0) / 1000u);
    res.ok = (res.meta_written == 6);
    if (res.ok) {
        char art_dir[200];
        std::snprintf(art_dir, sizeof(art_dir), "%s/art", opts.data_dir ? opts.data_dir : "ux0:data/pspgame");
        ensure_dir_tree(art_dir);
        char stamp_txt[160];
        const uint32_t icon_crc = crc32(art.icon0_png.data(), art.icon0_png.size());
        std::snprintf(stamp_txt, sizeof(stamp_txt), "PSPLA_V%u %s %08X %08X\n",
                      static_cast<unsigned>(kFormatVersion), title_id,
                      static_cast<unsigned>(iso_crc), static_cast<unsigned>(icon_crc));
        atomic_write_vita(stamp_path, reinterpret_cast<const uint8_t*>(stamp_txt), std::strlen(stamp_txt));
    }

    log_line(opts, "[livearea] %s: meta=%d/6 app=%d/6 promoter=0x%08X in %u ms (icon=%u bg=%u logo=%u startup=%u pic0=%u B)",
             title_id, res.meta_written, res.app_written, static_cast<unsigned>(res.promoter_rc), res.elapsed_ms,
             static_cast<unsigned>(art.icon0_png.size()), static_cast<unsigned>(art.bg_png.size()),
             static_cast<unsigned>(art.logo0_png.size()), static_cast<unsigned>(art.startup_png.size()),
             static_cast<unsigned>(art.pic0_png.size()));
    return res;
}
#endif

}  // namespace psp_livearea
