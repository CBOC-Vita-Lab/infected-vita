// app_movie_hwdec.cpp - SceAvcdec behind the framework's AvcDecoder (see app_movie_hwdec.h and docs/HWDEC.md).
//
// What it does for one movie:
//   1. The first access unit that carries an SPS sets everything up: the SPS gives the size (a multiple of 16, plus the crop), the
//      profile and the number of reference frames; sceSysmoduleLoadModule(SCE_SYSMODULE_AVCDEC), sceVideodecInitLibrary, the
//      decoder's work memory and one stream + frame block in physically contiguous memory, sceAvcdecCreateDecoder. The module,
//      library and memory are given back when the movie's decoder closes (sceMpegDelete), so the HD replacement movies, which use the
//      same single-stream library (app_hd_movie.cpp), can have it between movies: app_videodec_lease.h decides who has it.
//   2. Every unit is copied into the stream block and decoded with sceAvcdecDecode into SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER
//      (luma plane, then one plane of interleaved chroma: NV12, as in app_hd_movie.cpp). The picture is copied out into the Picture's three
//      planes (cropped, the chroma de-interleaved with NEON): the memory is non-cached, so this is one linear pass over about 196 KiB for a
//      480 x 272 picture.
//   3. The framework converts the Picture to the game's pixel format exactly as it does for FFmpeg's pictures.
//
// Everything that is not certain about this on a console (the chroma plane order, whether the picture is right at all) is checked by
// the framework against FFmpeg on the first movie of a session (AvcDecoder::Impl::verify_step). Anything the decoder refuses is
// reported to the framework as Unavailable (this movie only) or Error (the decoder is off for the session) and FFmpeg takes over.
#include "app_movie_hwdec.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <span>
#include <string>
#include <vector>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include <malloc.h>

#include <psp2/kernel/dmac.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/sysmodule.h>
#include <psp2/videodec.h>

#include "app_config.h"
#include "app_videodec_lease.h"
#include "progress_beat.h"
#include "movie/avc_decoder.hpp"
#include "platform.h"
#include "perf/fast_clock.hpp"

namespace app {
namespace {

using portablekit::movie::HwAvcBackend;
using portablekit::movie::HwResult;
using portablekit::movie::Picture;

constexpr uint32_t kMiB = 1024u * 1024u;
constexpr uint32_t kMaxWidth = 960u, kMaxHeight = 544u;   // what the console's decoder is asked for here (PSP movies are 480 x 272)
constexpr uint32_t kEsBytes = 1u * kMiB;                  // a PSP access unit is a few KiB to some ten KiB

// The chroma plane order the decoder is assumed to write: false = U then V (NV12), the order sceAvPlayer's pictures have.
// The self-check of the framework flips it when the first movie shows the decoder writes V first.
std::atomic<bool> g_swap_chroma{false};
std::atomic<bool> g_swap_init{false};

struct Block {
    SceUID uid{-1};
    void* base{};
    uint32_t size{};
};

bool alloc_block(const char* name, uint32_t bytes, Block& out, std::string& error) {
    const uint32_t size = (bytes + kMiB - 1u) & ~(kMiB - 1u);   // phycont blocks are 1 MiB granular
    const SceUID uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, size, nullptr);
    if (uid < 0) {
        char text[96];
        snprintf(text, sizeof(text), "no physically contiguous memory for %s (%u KiB, 0x%08X)", name, size / 1024u, (unsigned)uid);
        error = text;
        return false;
    }
    void* base = nullptr;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || base == nullptr) {
        sceKernelFreeMemBlock(uid);
        error = std::string("cannot map the block of ") + name;
        return false;
    }
    out.uid = uid;
    out.base = base;
    out.size = size;
    return true;
}

void free_block(Block& block) {
    if (block.uid >= 0) sceKernelFreeMemBlock(block.uid);
    block = Block{};
}

// ---- the SPS: just what the decoder is set up with ----
struct Sps {
    uint32_t profile{}, level{}, refs{};
    uint32_t aligned_w{}, aligned_h{};       // macroblock multiples: what the decoder writes
    uint32_t crop_l{}, crop_t{}, width{}, height{};
    bool full_range{};
};

struct Bits {
    const uint8_t* p;
    size_t n, pos{0};
    uint32_t u(int bits) {
        uint32_t v = 0;
        for (int i = 0; i < bits; ++i, ++pos) v = (v << 1) | (pos < n * 8u ? ((p[pos >> 3] >> (7u - (pos & 7u))) & 1u) : 0u);
        return v;
    }
    uint32_t ue() {
        int zeros = 0;
        while (zeros < 32 && pos < n * 8u && u(1) == 0u) ++zeros;
        return zeros == 0 ? 0u : ((1u << zeros) - 1u + u(zeros));
    }
    int32_t se() {
        const uint32_t k = ue();
        return (k & 1u) ? static_cast<int32_t>((k + 1u) / 2u) : -static_cast<int32_t>(k / 2u);
    }
    bool overrun() const { return pos > n * 8u; }
};

// `nal` starts at the NAL header byte. False for anything the decoder is not asked to take (field pictures, scaling lists, 4:2:2 ...).
bool parse_sps(const uint8_t* nal, size_t size, Sps& sps, std::string& why) {
    if (size < 5u) { why = "short SPS"; return false; }
    std::vector<uint8_t> rbsp;   // without emulation prevention bytes
    rbsp.reserve(size);
    for (size_t i = 1; i < size; ++i) {
        if (i >= 3u && nal[i] == 3u && nal[i - 1u] == 0u && nal[i - 2u] == 0u) continue;
        rbsp.push_back(nal[i]);
    }
    Bits b{rbsp.data(), rbsp.size()};
    sps.profile = b.u(8);
    b.u(8);
    sps.level = b.u(8);
    b.ue();   // sps id
    const uint32_t p = sps.profile;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 || p == 118 || p == 128 || p == 138) {
        const uint32_t chroma = b.ue();
        if (chroma != 1u) { why = "not 4:2:0"; return false; }
        if (b.ue() != 0u || b.ue() != 0u) { why = "not 8 bit"; return false; }
        b.u(1);
        if (b.u(1)) { why = "scaling matrices"; return false; }
    }
    if (p != 66u && p != 77u && p != 100u) { why = "profile " + std::to_string(p) + " (the decoder takes Baseline, Main, High)"; return false; }
    b.ue();   // log2_max_frame_num_minus4
    const uint32_t poc = b.ue();
    if (poc == 0u) {
        b.ue();
    } else if (poc == 1u) {
        b.u(1);
        b.se();
        b.se();
        const uint32_t n = b.ue();
        for (uint32_t i = 0; i < n && i < 256u; ++i) b.se();
    }
    sps.refs = b.ue();
    b.u(1);   // gaps
    const uint32_t w_mbs = b.ue() + 1u, h_units = b.ue() + 1u;
    const bool frame_mbs_only = b.u(1) != 0u;
    if (!frame_mbs_only) { why = "interlaced"; return false; }
    b.u(1);   // direct_8x8
    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (b.u(1)) {
        cl = b.ue();
        cr = b.ue();
        ct = b.ue();
        cb = b.ue();
    }
    if (b.u(1)) {   // VUI: only the range flag is read
        if (b.u(1) && b.u(8) == 255u) b.u(32);   // aspect ratio
        if (b.u(1)) b.u(1);                       // overscan
        if (b.u(1)) {                             // video signal type
            b.u(3);
            sps.full_range = b.u(1) != 0u;
        }
    }
    if (b.overrun()) { why = "truncated SPS"; return false; }
    sps.aligned_w = w_mbs * 16u;
    sps.aligned_h = h_units * 16u;
    sps.crop_l = cl * 2u;
    sps.crop_t = ct * 2u;
    const uint32_t crop_w = (cl + cr) * 2u, crop_h = (ct + cb) * 2u;
    if (crop_w >= sps.aligned_w || crop_h >= sps.aligned_h) { why = "bad crop"; return false; }
    sps.width = sps.aligned_w - crop_w;
    sps.height = sps.aligned_h - crop_h;
    if (sps.aligned_w > kMaxWidth || sps.aligned_h > kMaxHeight || sps.aligned_w < 64u || sps.aligned_h < 64u) {
        why = "size " + std::to_string(sps.aligned_w) + "x" + std::to_string(sps.aligned_h);
        return false;
    }
    return true;
}

// The first SPS among the first bytes of an Annex B unit; false if there is none.
bool find_sps(std::span<const uint8_t> d, const uint8_t*& nal, size_t& size) {
    const size_t limit = std::min<size_t>(d.size(), 1024u);
    for (size_t k = 0; k + 4u < limit; ++k) {
        if (d[k] == 0u && d[k + 1u] == 0u && d[k + 2u] == 1u && (d[k + 3u] & 0x1Fu) == 7u) {
            size_t end = k + 3u;
            while (end + 2u < d.size() && !(d[end] == 0u && d[end + 1u] == 0u && (d[end + 2u] == 1u || (d[end + 2u] == 0u && end + 3u < d.size() && d[end + 3u] == 1u)))) ++end;
            if (end + 2u >= d.size()) end = d.size();
            nal = d.data() + k + 3u;
            size = end - (k + 3u);
            return true;
        }
    }
    return false;
}

void deinterleave(const uint8_t* src, uint8_t* a, uint8_t* b, size_t n) {
    size_t i = 0;
#if defined(__ARM_NEON)
    for (; i + 16u <= n; i += 16u) {
        const uint8x16x2_t v = vld2q_u8(src + 2u * i);
        vst1q_u8(a + i, v.val[0]);
        vst1q_u8(b + i, v.val[1]);
    }
#endif
    for (; i < n; ++i) {
        a[i] = src[2u * i];
        b[i] = src[2u * i + 1u];
    }
}

class MovieBackend final : public HwAvcBackend {
public:
    MovieBackend() {
        if (!g_swap_init.exchange(true)) g_swap_chroma.store(cfg_str("movie_hwdec_chroma", "uv") == "vu");
    }
    ~MovieBackend() override { shutdown(); }

    const char* name() const override { return "hw"; }
    const char* last_error() const override { return error_.c_str(); }
    void last_timing(double& call_us, double& copy_us) const override {
        call_us = call_us_;
        copy_us = copy_us_;
    }
    void set_swap_chroma(bool swap) override { g_swap_chroma.store(swap); }

    HwResult decode(std::span<const uint8_t> unit, Picture& picture) override {
        call_us_ = copy_us_ = 0.0;
        if (dead_) return HwResult::Unavailable;
        if (!started_) {
            HwResult r = HwResult::NoPicture;
            if (!start(unit, r)) return r;
        }
        if (unit.size() > kEsBytes) return fail(HwResult::Unavailable, "access unit of " + std::to_string(unit.size()) + " bytes exceeds the stream buffer");
        memcpy(es_.base, unit.data(), unit.size());
        uint8_t* out = static_cast<uint8_t*>(io_.base) + kEsBytes;
        SceAvcdecAu au{};
        au.pts.upper = 0u;
        au.pts.lower = static_cast<uint32_t>(units_);
        au.dts = au.pts;
        au.es.pBuf = es_.base;
        au.es.size = static_cast<uint32_t>(unit.size());
        SceAvcdecPicture pic{};
        pic.size = sizeof(pic);
        pic.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER;
        pic.frame.framePitch = sps_.aligned_w;
        pic.frame.frameWidth = sps_.aligned_w;
        pic.frame.frameHeight = sps_.aligned_h;
        pic.frame.pPicture[0] = out;
        pic.frame.pPicture[1] = out + static_cast<size_t>(sps_.aligned_w) * sps_.aligned_h;
        SceAvcdecPicture* pics[1] = {&pic};
        SceAvcdecArrayPicture array{};
        array.numOfElm = 1u;
        array.pPicture = pics;
        const auto t0 = portablekit::fast_clock::now();
        plat::beat(plat::kBeatMovieHw, "avcdec");
        const int r = sceAvcdecDecode(&ctrl_, &au, &array);
        const auto t1 = portablekit::fast_clock::now();
        plat::beat(plat::kBeatMovieHw, "avcdec-done");
        call_us_ = std::chrono::duration<double, std::micro>(t1 - t0).count();
        ++units_;
        if (r < 0) {
            char text[64];
            snprintf(text, sizeof(text), "sceAvcdecDecode failed (0x%08X) on unit %u", (unsigned)r, (unsigned)units_);
            return fail(HwResult::Error, text);
        }
        if (array.numOfOutput == 0u) return HwResult::NoPicture;
        const uint8_t* source = out;
        if (scratch_ != nullptr) {
            // The frame is in non-cached memory, where a CPU read costs ~280 ns per 16 bytes (3.4 ms a 480x272 picture on a console). The DMA
            // controller copies it to ordinary cached memory instead (sceDmacMemcpy writes back and invalidates the CPU caches of both ranges
            // itself), and the planes are then read from the cache.
            const uint32_t bytes = (sps_.aligned_w * sps_.aligned_h * 3u / 2u + 63u) & ~63u;
            plat::beat(plat::kBeatMovieHw, "dmac");
            if (sceDmacMemcpy(scratch_, out, bytes) >= 0) {
                source = scratch_;
            } else {
                plat::logf("moviehw: sceDmacMemcpy failed, reading the frame with the CPU from now on");
                free(scratch_);
                scratch_ = nullptr;
            }
        }
        plat::beat(plat::kBeatMovieHw, "copy-out");
        copy_out(source, picture);
        plat::beat(plat::kBeatMovieHw, "idle");
        copy_us_ = std::chrono::duration<double, std::micro>(portablekit::fast_clock::now() - t1).count();
        return HwResult::Picture;
    }

    // A jump in the stream: a fresh decoder (the API has no flush), which waits for the next IDR by itself.
    void reset() override {
        if (!started_ || dead_) return;
        sceAvcdecDeleteDecoder(&ctrl_);
        memset(&ctrl_, 0, sizeof(ctrl_));
        decoder_created_ = false;
        if (!create_decoder()) dead_ = true;
    }

private:
    HwResult fail(HwResult kind, const std::string& text) {
        error_ = text;
        if (kind == HwResult::Error) dead_ = true;
        return kind;
    }

    bool start(std::span<const uint8_t> unit, HwResult& result) {
        const uint8_t* nal = nullptr;
        size_t nal_size = 0;
        if (!find_sps(unit, nal, nal_size)) {
            // Units before the first SPS cannot be decoded by anyone; give up on the hardware if it takes long.
            if (++no_sps_ > 16u) result = fail(HwResult::Unavailable, "no SPS in the first units");
            else result = HwResult::NoPicture;
            return false;
        }
        std::string why;
        if (!parse_sps(nal, nal_size, sps_, why)) {
            result = fail(HwResult::Unavailable, "stream not suitable: " + why);
            return false;
        }
        if (!videodec_lease_acquire(VideodecOwner::GameMovie)) {
            result = fail(HwResult::Unavailable, "the hardware decoder is in use (HD movie)");
            return false;
        }
        lease_ = true;
        int r = sceSysmoduleLoadModule(SCE_SYSMODULE_AVCDEC);
        if (r < 0) {
            char text[64];
            snprintf(text, sizeof(text), "sceSysmoduleLoadModule(AVCDEC) failed (0x%08X)", (unsigned)r);
            result = fail(HwResult::Unavailable, text);
            shutdown();
            return false;
        }
        module_ = true;
        query_.horizontal = sps_.aligned_w;
        query_.vertical = sps_.aligned_h;
        query_.numOfRefFrames = std::min<uint32_t>(std::max<uint32_t>(sps_.refs, 1u) + 1u, 16u);
        SceVideodecQueryInitInfoHwAvcdec init{};
        init.size = sizeof(init);
        init.horizontal = query_.horizontal;
        init.vertical = query_.vertical;
        init.numOfRefFrames = query_.numOfRefFrames;
        init.numOfStreams = 1;
        r = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
        if (r < 0) {
            char text[64];
            snprintf(text, sizeof(text), "sceVideodecInitLibrary failed (0x%08X)", (unsigned)r);
            result = fail(HwResult::Unavailable, text);
            shutdown();
            return false;
        }
        library_ = true;
        SceAvcdecDecoderInfo info{};
        r = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &query_, &info);
        std::string error;
        if (r < 0) {
            char text[64];
            snprintf(text, sizeof(text), "sceAvcdecQueryDecoderMemSize failed (0x%08X)", (unsigned)r);
            result = fail(HwResult::Unavailable, text);
            shutdown();
            return false;
        }
        const uint32_t frame_bytes = sps_.aligned_w * sps_.aligned_h * 3u / 2u;
        if (!alloc_block("movie_dec", info.frameMemSize, decoder_, error) || !alloc_block("movie_io", kEsBytes + frame_bytes, io_, error)) {
            result = fail(HwResult::Unavailable, error);
            shutdown();
            return false;
        }
        es_ = Block{-1, io_.base, kEsBytes};   // a view of the first part of io_ (not freed separately)
        if (!create_decoder()) {
            result = HwResult::Unavailable;
            shutdown();
            return false;
        }
        started_ = true;
        if (cfg_int("movie_hwdec_dma", 1) != 0) {
            const uint32_t bytes = (sps_.aligned_w * sps_.aligned_h * 3u / 2u + 63u) & ~63u;
            scratch_ = static_cast<uint8_t*>(memalign(64, bytes));   // null: the CPU reads the frame itself
        }
        plat::logf("moviehw: decoder ready: %ux%u (crop %ux%u), profile %u level %u, %u reference frames, decoder %u KiB + stream/frame %u KiB, chroma %s, frame copy %s",
                   sps_.aligned_w, sps_.aligned_h, sps_.width, sps_.height, sps_.profile, sps_.level, query_.numOfRefFrames,
                   decoder_.size / 1024u, io_.size / 1024u, g_swap_chroma.load() ? "VU" : "UV", scratch_ != nullptr ? "DMA" : "CPU");
        return true;
    }

    bool create_decoder() {
        memset(&ctrl_, 0, sizeof(ctrl_));
        ctrl_.frameBuf.pBuf = decoder_.base;
        ctrl_.frameBuf.size = decoder_.size;
        const int r = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &ctrl_, &query_);
        if (r < 0) {
            char text[64];
            snprintf(text, sizeof(text), "sceAvcdecCreateDecoder failed (0x%08X)", (unsigned)r);
            error_ = text;
            return false;
        }
        decoder_created_ = true;
        return true;
    }

    void copy_out(const uint8_t* frame, Picture& picture) {
        const uint32_t w = sps_.width, h = sps_.height, pitch = sps_.aligned_w;
        picture.width = w;
        picture.height = h;
        picture.full_range = sps_.full_range;
        picture.y.resize(static_cast<size_t>(w) * h);
        const uint32_t cw = (w + 1u) / 2u, ch = (h + 1u) / 2u;
        picture.cb.resize(static_cast<size_t>(cw) * ch);
        picture.cr.resize(static_cast<size_t>(cw) * ch);
        const uint8_t* y = frame + static_cast<size_t>(sps_.crop_t) * pitch + sps_.crop_l;
        if (w == pitch) {
            memcpy(picture.y.data(), y, static_cast<size_t>(w) * h);
        } else {
            for (uint32_t row = 0; row < h; ++row) memcpy(picture.y.data() + static_cast<size_t>(row) * w, y + static_cast<size_t>(row) * pitch, w);
        }
        const uint8_t* uv = frame + static_cast<size_t>(sps_.aligned_w) * sps_.aligned_h + static_cast<size_t>(sps_.crop_t / 2u) * pitch + (sps_.crop_l & ~1u);
        const bool swap = g_swap_chroma.load(std::memory_order_relaxed);
        uint8_t* first = swap ? picture.cr.data() : picture.cb.data();
        uint8_t* second = swap ? picture.cb.data() : picture.cr.data();
        for (uint32_t row = 0; row < ch; ++row)
            deinterleave(uv + static_cast<size_t>(row) * pitch, first + static_cast<size_t>(row) * cw, second + static_cast<size_t>(row) * cw, cw);
    }

    // Everything start() took, in reverse order; safe with part of it missing.
    void shutdown() {
        if (decoder_created_) sceAvcdecDeleteDecoder(&ctrl_);
        decoder_created_ = false;
        free_block(io_);
        free_block(decoder_);
        es_ = Block{};
        free(scratch_);
        scratch_ = nullptr;
        if (library_) sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
        library_ = false;
        if (module_) sceSysmoduleUnloadModule(SCE_SYSMODULE_AVCDEC);
        module_ = false;
        if (lease_) videodec_lease_release(VideodecOwner::GameMovie);
        lease_ = false;
        started_ = false;
    }

    Sps sps_{};
    SceAvcdecQueryDecoderInfo query_{};
    SceAvcdecCtrl ctrl_{};
    Block decoder_, io_, es_;
    uint8_t* scratch_{};   // cached copy of the decoder's frame (see decode)
    bool lease_{}, module_{}, library_{}, decoder_created_{}, started_{}, dead_{};
    unsigned no_sps_{}, units_{};
    std::string error_;
    double call_us_{}, copy_us_{};
};

std::unique_ptr<HwAvcBackend> make_backend() {
    if (cfg_int("movie_hwdec", 0) == 0) return nullptr;
    // The decoder is taken by an HD movie (or another movie): FFmpeg opens at once instead of after a failed first unit.
    if (videodec_lease_state().load() != static_cast<int>(VideodecOwner::None)) return nullptr;
    return std::make_unique<MovieBackend>();
}

}  // namespace

void movie_hwdec_install() {
    // movie_hwdec is off by default. A registered factory makes AvcDecoder::hw_wanted() true, and AvcDecoder::prewarm() then
    // skips opening FFmpeg ahead of the movie ("FFmpeg is only opened if it has to take over"): with the factory registered and
    // make_backend() returning null (movie_hwdec=0) every movie opened FFmpeg synchronously on the guest thread. Register only when asked.
    const long want = cfg_int("movie_hwdec", 0);
    if (want == 0) {
        plat::logf("moviehw: hardware H.264 decoder off (movie_hwdec=0, the default): FFmpeg decodes, pre-opened as before");
        return;
    }
    portablekit::movie::set_hw_avc_factory(&make_backend);
    plat::logf("moviehw: hardware H.264 decoder registered (movie_hwdec=%ld; loaded with the first movie)", want);
}

}  // namespace app
