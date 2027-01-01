// platform/vita/gl_vita.cpp - GL context via vitaGL (see /VITAGL_NOTES.md for the reasoning behind every setting).
#include "../platform.h"
#include "../progress_beat.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>

#include <vitaGL.h>
#include <vitashark.h>

extern "C" GLboolean is_shark_online;

namespace plat {
namespace {
std::atomic<bool> g_gl_ready{false};
std::atomic<int> g_gl_thread_id{-1};
GlOverlayFn g_overlay = nullptr;
GlOverlayFn g_comp_draw = nullptr;
GlOverlayVersionFn g_comp_version = nullptr;
GLuint g_comp_tex = 0;
uint32_t* g_comp_buf = nullptr;
unsigned g_comp_last = 0;
const char* g_comp_src[2] = {nullptr, nullptr};   // vertex and fragment shader, GLSL ES 1.00
void (*g_comp_lost)() = nullptr;
GLuint g_comp_program = 0, g_comp_vao = 0;
int g_w = 960, g_h = 544;

// Paths vitaGL/vitaShaRK try, in this order (gxm.c start_shader_compiler / vitashark.c DEFAULT_SHACCCG_PATH).
const char* const kShaccCgPaths[2] = {"ur0:/data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"};

bool exists(const char* path) {
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    return sceIoGetstat(path, &st) >= 0;
}

void display_cb(void* fb) {
    if (g_overlay) g_overlay(fb, g_w, g_h, ((g_w + 63) / 64) * 64);
}

GLuint overlay_shader(GLenum type, const char* text) {
    const GLuint shader = text ? glCreateShader(type) : 0;
    if (!shader) return 0;
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);   // from the shader pack; else from the cache folder; else libshacccg
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    glDeleteShader(shader);
    return 0;
}

// The overlay's own program and vertex array. The fixed-function pipeline would do, but vitaGL makes its shaders with libshacccg at the
// first draw: a console without it has none. False when the program cannot be made either.
bool overlay_program() {
    if (g_comp_program) return true;
    const GLuint vs = overlay_shader(GL_VERTEX_SHADER, g_comp_src[0]);
    const GLuint fs = vs ? overlay_shader(GL_FRAGMENT_SHADER, g_comp_src[1]) : 0;
    GLint ok = 0;
    GLuint program = 0;
    if (fs) {
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glBindAttribLocation(program, 0, "a_position");
        glBindAttribLocation(program, 2, "a_texcoord");
        glLinkProgram(program);
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!ok) {
        if (program) glDeleteProgram(program);
        return false;
    }
    glUseProgram(program);
    const GLint sampler = glGetUniformLocation(program, "u_texture");
    if (sampler != -1) glUniform1i(sampler, 0);
    // A vertex array of its own: the renderer's (0) keeps its pointers and enabled arrays.
    glGenVertexArrays(1, &g_comp_vao);
    glBindVertexArray(g_comp_vao);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(2);
    glBindVertexArray(0);
    g_comp_program = program;
    return true;
}

// The GPU-composed overlay (see platform.h): texture upload when the content changed, then one blended quad. Everything it touches is
// set explicitly; the caller forgets its cached state afterwards.
void composite_overlay() {
    if (!overlay_program()) {   // before version(): the display callback of this very swap counts it as well
        logf("GL: the overlay's program is neither in the shader pack nor can it be compiled: the overlay is drawn by the CPU");
        const GlOverlayFn draw = g_comp_draw;
        g_comp_draw = nullptr;
        if (g_comp_lost) g_comp_lost();
        gl_set_overlay(draw);
        return;
    }
    const unsigned v = g_comp_version ? g_comp_version() : 0;
    if (!v || !g_comp_draw) return;
    if (!g_comp_tex) {
        g_comp_buf = (uint32_t*)calloc((size_t)g_w * g_h, 4);
        if (!g_comp_buf) return;
        glGenTextures(1, &g_comp_tex);
        glBindTexture(GL_TEXTURE_2D, g_comp_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g_w, g_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_comp_buf);
        g_comp_last = 0;
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_comp_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (v != g_comp_last) {
        memset(g_comp_buf, 0, (size_t)g_w * g_h * 4);
        g_comp_draw(g_comp_buf, g_w, g_h, g_w);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, g_comp_buf);
        g_comp_last = v;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindVertexArray(0);
    glUseProgram(g_comp_program);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glViewport(0, 0, g_w, g_h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    // x, y in clip space, u, v; buffer row 0 is the top of the screen
    static const float quad[16] = {-1.f, -1.f, 0.f, 1.f, 1.f, -1.f, 1.f, 1.f, -1.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f};
    glBindVertexArray(g_comp_vao);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), quad);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), quad + 2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glUseProgram(0);
    glDepthMask(GL_TRUE);
}
}  // namespace

bool gl_shader_compiler_available() {
    if (is_shark_online) return true;
    for (const char* p : kShaccCgPaths)
        if (exists(p)) return true;
    return false;
}

// vitaGL patch 0006: a scene that would not begin (after eight tries): the library stops the process after this returns.
// vitaGL's own log is compiled out of the release build, so this is the only trace of why the app went back to the home screen.
static void scene_fail_cb(int gxm_error, int on_display) {
    logf("GL: FATAL sceGxmBeginScene refused (0x%08X) on %s after 8 tries: stopping instead of drawing into a scene that never began",
         (unsigned)gxm_error, on_display ? "the display" : "a framebuffer object");
    log_flush();
}

bool gl_init(const GlParams& p) {
    if (g_gl_ready) return true;

    // 1. libshacccg.suprx: not fatal (a pre-shipped shader cache can still serve the shaders) but it must be loud.
    bool have_cc = gl_shader_compiler_available();
    if (!have_cc) {
        logf("GL: no shader compiler (libshacccg.suprx not found at %s or %s). Optional: install it with ShaRKBR33D for the rarely used "
             "effects. The game's shaders come from the shipped shader cache; a shader that is not in the cache fails to compile "
             "(GL_INVALID_OPERATION).",
             kShaccCgPaths[0], kShaccCgPaths[1]);
    } else {
        logf("GL: libshacccg.suprx present");
    }

    // 2. vitaGL options that must be set before vglInit*
    vglSetSceneFailCallback(scene_fail_cb);
    bool have_pack = false;
    {
        const char* cache_rel = (p.shader_cache_dir && p.shader_cache_dir[0]) ? p.shader_cache_dir : "shader_cache";
        char pack_rel[200];
        snprintf(pack_rel, sizeof(pack_rel), "%s/shaders.vgxpack", cache_rel);
        char pack_path[256];
        if (path_resolve(Root::App, pack_rel, pack_path, sizeof(pack_path)) && vglSetupShaderPack(pack_path)) {
            have_pack = true;
            uint32_t entries = 0;
            vglGetShaderPackStats(&entries, nullptr, nullptr);
            logf("GL: loaded shader pack %s (%u shaders)", pack_path, (unsigned)entries);
        } else if (path_resolve_data_fallback(pack_rel, pack_path, sizeof(pack_path)) && vglSetupShaderPack(pack_path)) {
            have_pack = true;
            uint32_t entries = 0;
            vglGetShaderPackStats(&entries, nullptr, nullptr);
            logf("GL: loaded shader pack %s (%u shaders)", pack_path, (unsigned)entries);
        }
    }
    if (have_pack) {
        vglSetLazyShaderCompiler(GL_TRUE);
    }
    if (p.shader_cache_dir) {
        char path[200];
        if (path_resolve(Root::Data, p.shader_cache_dir, path, sizeof(path))) {
            dir_make(Root::Data, p.shader_cache_dir);
            size_t n = strlen(path);
            while (n && path[n - 1] == '/') path[--n] = 0;
            vglSetShaderCachePath(path);   // vitaGL then reads/writes <path>/v3/{v,f}/<XX>/<H>.gxp, H = XXH3_64bits(raw GLSL) printed %016llX (zero padded), XX = H>>56 printed %02X
            logf("GL: shader cache root %s", path);
        }
    }
    const int vdm_ring_kib = p.vdm_ring_kib > 0 ? p.vdm_ring_kib : 256;
    const int vertex_ring_kib = p.vertex_ring_kib > 0 ? p.vertex_ring_kib : 2048;
    const int fragment_ring_kib = p.fragment_ring_kib > 0 ? p.fragment_ring_kib : 1024;
    const int usse_ring_kib = p.usse_ring_kib > 0 ? p.usse_ring_kib : 64;
    vglSetVDMBufferSize((uint32_t)vdm_ring_kib * 1024);
    vglSetVertexBufferSize((uint32_t)vertex_ring_kib * 1024);
    vglSetFragmentBufferSize((uint32_t)fragment_ring_kib * 1024);
    vglSetUSSEBufferSize((uint32_t)usse_ring_kib * 1024);
    if (p.param_buffer_mib > 0) vglSetParamBufferSize((uint32_t)p.param_buffer_mib * 1024 * 1024);
    vglUseCachedMem(p.use_cached_mem ? GL_TRUE : GL_FALSE);
    vglSetupScratchMemory(p.scratch_for_dynamic ? GL_TRUE : GL_FALSE, p.scratch_for_stream ? GL_TRUE : GL_FALSE);   // no-op unless libvitaGL_fast.a
    vglSetCircularPoolSize((uint32_t)p.circular_pool_mib * 1024 * 1024);
    vglSetWriteCopyFallback(1);
    vglSetWriteCopy(p.wrcopy_mode);
    vglSetTextureCopyDma(1);
    vglSetDrawCaches(VGL_DRAWCACHE_UNIREUSE | (p.unihist ? VGL_DRAWCACHE_UNIHIST : 0u));
    vglSetUniHistCap(2048);
    vglSetRenderTargetPool(24, 0);
    vglSetFramebufferDetachKeep(GL_TRUE);
    vglSetTiledTargets(1);
    vglSetTiledOffscreenDepth(GL_TRUE);
    if (p.scratch_for_stream && p.cached_stream_kib > 0) {
        vglSetupCachedStream(p.cached_stream_kib * 1024u, nullptr);
        vglSetStreamFlushAtScene(GL_TRUE);
    }
    vglSetDisplayBufferCount(p.display_buffers);
    if (p.gc_on_core2) vglSetupGarbageCollector(0x10000100 + 8, helper_core() == 3 ? 0x80000 : SCE_KERNEL_CPU_MASK_USER_2);   // a bit less urgent than default; on core 3 when the system lets us
    {
        // Scenes per frame of the render targets (see GlParams). Out-of-range values are clamped: 8 is sceGxm's maximum
        // (SCE_GXM_MAX_SCENES_PER_RENDERTARGET) and the library, built without error checks, does not validate.
        const auto clamp_scenes = [](int n) { return n < 0 ? 0 : (n > 8 ? 8 : n); };
        const int display_scenes = clamp_scenes(p.rt_scenes_display);
        const int fbo_scenes = clamp_scenes(p.rt_scenes_fbo);
        if (display_scenes > 0 || fbo_scenes > 0)
            vglSetupRenderTargetScenesNum((uint8_t)(display_scenes > 0 ? display_scenes : 1), (uint8_t)(fbo_scenes > 0 ? fbo_scenes : 1));
        logf("GL: render targets are created for %d scene(s) a frame (display) and %d (framebuffer objects)%s",
             display_scenes > 0 ? display_scenes : 1, fbo_scenes > 0 ? fbo_scenes : 1,
             display_scenes > 0 || fbo_scenes > 0 ? "" : " (vitaGL's default)");
    }
    const int shark_opt_clamped = p.shark_opt_level < 0 ? 0 : (p.shark_opt_level > 4 ? 4 : p.shark_opt_level);
    vglSetupRuntimeShaderCompilerFrag((shark_opt)shark_opt_clamped, p.shark_fastmath ? 1 : 0, p.shark_fastprecision ? 1 : 0,
                                      p.shark_fastint ? 1 : 0);
    if (p.display_buffers < 3) vglUseTripleBuffering(GL_FALSE);
    if (g_overlay) vglSetDisplayCallback(display_cb);

    // 3. memory thresholds. vglInitWithCustomThreshold calls init_gxm() FIRST (loading libshacccg + GC stack, ~6-8 MiB of
    //    size_user) and THEN computes ram_pool = free_after_init_gxm - ram_thr. Compensate by 8 MiB so ram_pool_mib is
    //    honoured, while keeping at least 76 MiB of user RAM free for the 66 MiB guest arena and thread stacks.
    SceKernelFreeMemorySizeInfo fm;
    memset(&fm, 0, sizeof(fm));
    fm.size = sizeof(fm);
    sceKernelGetFreeMemorySize(&fm);
    const int64_t MiB = 1024 * 1024;
    const int64_t stream_arena_bytes = (p.scratch_for_stream && p.cached_stream_kib > 0)
        ? (int64_t)p.cached_stream_kib * 1024 * (p.display_buffers > 0 ? p.display_buffers : 3)
        : 0;
    const int64_t kInitGxmRamOverhead = 8 * MiB + stream_arena_bytes;
    // Reserve enough USER_RW for the 66 MiB guest arena, on-device AOT RX code (~8-12 MiB), lazy libshacccg (~8 MiB),
    // thread stacks, AND stream_arena_bytes (allocated inside vglInit after the threshold calculation).
    const int64_t kMinUserReserve = 92 * MiB + stream_arena_bytes;
    int64_t want_ram_thr = (int64_t)fm.size_user - ((int64_t)p.ram_pool_mib * MiB + kInitGxmRamOverhead);
    if (want_ram_thr < kMinUserReserve) want_ram_thr = fm.size_user > kMinUserReserve ? kMinUserReserve : (int64_t)fm.size_user;
    if (want_ram_thr < 0) want_ram_thr = 0;
    int ram_thr = (int)want_ram_thr;
    int cdram_thr = p.cdram_pool_mib >= 0 ? (fm.size_cdram > p.cdram_pool_mib * MiB ? (int)(fm.size_cdram - p.cdram_pool_mib * MiB) : 0)
                                          : (int)(p.cdram_keep_mib * MiB);
    int phy_thr = fm.size_phycont > p.phycont_pool_mib * MiB ? (int)(fm.size_phycont - p.phycont_pool_mib * MiB) : 0;
    int cdlg_thr = p.cdlg_pool_mib > 0 ? (int)(0x8C6000 - p.cdlg_pool_mib * MiB) : 0x8C6000;   // 0x8C6000 = SCE_KERNEL_MAX_MAIN_CDIALOG_MEM_SIZE (vitaGL-internal)
    if (cdlg_thr < 0) cdlg_thr = 0;

    // With HAVE_ACCURATE_MSAA=1 (selective_msaa=true), keep Display FBO 0 at 1x MSAA unless direct_fbo0_msaa is active
    // with msaa > 0 (so 1-scene direct rendering onto Display FBO 0 gets native hardware MSAA without an offscreen 3D FBO).
    const int display_msaa = (p.selective_msaa && !(p.direct_fbo0_msaa && p.msaa > 0)) ? 0 : p.msaa;
    SceGxmMultisampleMode ms = display_msaa >= 4 ? SCE_GXM_MULTISAMPLE_4X : (display_msaa >= 2 ? SCE_GXM_MULTISAMPLE_2X : SCE_GXM_MULTISAMPLE_NONE);
    logf("GL: init %dx%d msaa=%d (display=%d selective=%d direct_fbo0=%d) shark=%d(%d/%d/%d) unihist=%d stream=%u KiB vsync=%d bufs=%d | free before: user=%d KiB cdram=%d KiB phycont=%d KiB | thresholds ram=%d cdram=%d phy=%d cdlg=%d",
         p.width, p.height, p.msaa, display_msaa, (int)p.selective_msaa, (int)p.direct_fbo0_msaa, p.shark_opt_level, (int)p.shark_fastmath,
         (int)p.shark_fastprecision, (int)p.shark_fastint, (int)p.unihist, (unsigned)p.cached_stream_kib, (int)p.vsync,
         p.display_buffers, (int)(fm.size_user / 1024), (int)(fm.size_cdram / 1024), (int)(fm.size_phycont / 1024),
         ram_thr, cdram_thr, phy_thr, cdlg_thr);
    uint64_t t0 = now_us();
    GLboolean fallback = vglInitWithCustomThreshold(p.legacy_pool_bytes, p.width, p.height, ram_thr, cdram_thr, phy_thr, cdlg_thr, ms);
    uint64_t dt = now_us() - t0;
    // NOTE: the return value is "display size had to fall back to the maximum", not an error flag; vitaGL has no failure return.
    g_w = p.width; g_h = p.height;
    if (fallback) {
        int mw = 0, mh = 0;
        sceDisplayGetMaximumFrameBufResolution(&mw, &mh);
        g_w = mw < g_w ? mw : g_w; g_h = mh < g_h ? mh : g_h;
        logf("GL: requested size exceeds the display maximum; vitaGL fell back to %dx%d", g_w, g_h);
    }
    vglWaitVblankStart(p.vsync ? GL_TRUE : GL_FALSE);
    g_gl_thread_id.store(thread_current_id(), std::memory_order_release);
    g_gl_ready.store(true, std::memory_order_release);
    MemInfo mi;
    mem_info(&mi);
    logf("GL: vitaGL up in %u ms | pools: ram free %u/%u KiB, cdram free %u/%u KiB, phycont %u/%u KiB | system free after: user=%d KiB cdram=%d KiB",
         (unsigned)(dt / 1000), (unsigned)(vglMemFree(VGL_MEM_RAM) / 1024), (unsigned)(vglMemTotal(VGL_MEM_RAM) / 1024),
         (unsigned)(vglMemFree(VGL_MEM_VRAM) / 1024), (unsigned)(vglMemTotal(VGL_MEM_VRAM) / 1024),
         (unsigned)(vglMemFree(VGL_MEM_PHYCONT) / 1024), (unsigned)(vglMemTotal(VGL_MEM_PHYCONT) / 1024), (int)(mi.user_free / 1024),
         (int)(mi.cdram_free / 1024));
    return true;
}

bool gl_is_ready() { return g_gl_ready.load(std::memory_order_acquire); }
bool gl_is_current_thread() {
    return g_gl_ready.load(std::memory_order_acquire) &&
           g_gl_thread_id.load(std::memory_order_acquire) == thread_current_id();
}
namespace {
std::atomic<uint32_t> g_bins[5] = {};
std::atomic<int> g_present_interval{1};
std::atomic<int> g_wanted_interval{-1};   // set from any thread, applied on the GL thread in gl_swap()
uint32_t g_last_vcount = 0;
bool g_have_vcount = false;
// The 10 second histogram of the log.
uint64_t g_pace_window[5] = {};
uint64_t g_pace_window_start_us = 0;
// One second window, logged ([pace1]) only when an actual hitch occurred (3+ vblanks, >=40 ms interval, or non-2-vblank
// pacing at swap interval 2): smooth 60 fps stays silent, so every line is a real stutter with vglSwapBuffers stall ms.
uint64_t g_p1_bins[5] = {};
// How long the GL thread sat in vglSwapBuffers (the display queue full: waiting for a buffer to come free), in the [pace1] line.
uint64_t g_swap_sum_us = 0, g_swap_max_us = 0, g_swap_n = 0;
uint64_t g_p1_start_us = 0, g_p1_last_us = 0, g_p1_min_us = ~0ull, g_p1_max_us = 0;

void apply_pending_interval() {
    const int want = g_wanted_interval.exchange(-1, std::memory_order_acq_rel);
    if (want < 0) return;
    g_present_interval.store(want, std::memory_order_relaxed);
    if (want <= 1) vglWaitVblankStart(want ? GL_TRUE : GL_FALSE);
    else eglSwapInterval((EGLDisplay)0, want);
}

void pace_note() {
    const uint32_t vc = (uint32_t)sceDisplayGetVcount();
    const uint64_t t = now_us();
    if (g_have_vcount) {
        const uint32_t d = vc - g_last_vcount;
        const int bin = d >= 4 ? 4 : (int)d;
        g_bins[bin].fetch_add(1, std::memory_order_relaxed);
        g_pace_window[bin]++;
        g_p1_bins[bin]++;
    } else {
        g_pace_window_start_us = t;
    }
    g_last_vcount = vc;
    g_have_vcount = true;
    if (g_p1_start_us == 0) g_p1_start_us = t;
    if (g_p1_last_us != 0) {
        const uint64_t dt = t - g_p1_last_us;
        g_p1_min_us = dt < g_p1_min_us ? dt : g_p1_min_us;
        g_p1_max_us = dt > g_p1_max_us ? dt : g_p1_max_us;
    }
    g_p1_last_us = t;
    if (t - g_p1_start_us >= 1000000ull) {
        const int interval = g_present_interval.load(std::memory_order_relaxed);
        const bool hitch = (g_p1_bins[3] || g_p1_bins[4] || g_p1_max_us >= 40000ull) ||
                           (interval == 2 && (g_p1_bins[0] || g_p1_bins[1] || g_p1_bins[3] || g_p1_bins[4]));
        if (hitch) {
            logf("[pace1] %.2fs: vblanks between presents 0:%llu 1:%llu 2:%llu 3:%llu 4+:%llu, present interval min %.1f max %.1f ms | vglSwapBuffers mean %.1f max %.1f ms",
                 (t - g_p1_start_us) / 1e6, (unsigned long long)g_p1_bins[0], (unsigned long long)g_p1_bins[1],
                 (unsigned long long)g_p1_bins[2], (unsigned long long)g_p1_bins[3], (unsigned long long)g_p1_bins[4],
                 g_p1_min_us == ~0ull ? 0.0 : g_p1_min_us / 1000.0, g_p1_max_us / 1000.0,
                 g_swap_n ? g_swap_sum_us / 1000.0 / (double)g_swap_n : 0.0, g_swap_max_us / 1000.0);
        }
        for (uint64_t& b : g_p1_bins) b = 0;
        g_swap_sum_us = g_swap_max_us = g_swap_n = 0;
        g_p1_start_us = t;
        g_p1_min_us = ~0ull;
        g_p1_max_us = 0;
    }
    if (t - g_pace_window_start_us >= 10000000ull) {
        const uint64_t n = g_pace_window[0] + g_pace_window[1] + g_pace_window[2] + g_pace_window[3] + g_pace_window[4];
        const double vblanks = (double)(g_pace_window[1] + 2 * g_pace_window[2] + 3 * g_pace_window[3]) + 4.0 * (double)g_pace_window[4];
        logf("[pace] %.1fs: %llu presents, vblanks between presents: 1:%llu 2:%llu 3:%llu 4+:%llu (same vblank:%llu) mean %.2f, swap interval %d",
             (t - g_pace_window_start_us) / 1e6, (unsigned long long)n, (unsigned long long)g_pace_window[1], (unsigned long long)g_pace_window[2],
             (unsigned long long)g_pace_window[3], (unsigned long long)g_pace_window[4], (unsigned long long)g_pace_window[0],
             n ? vblanks / (double)n : 0.0, g_present_interval.load(std::memory_order_relaxed));
        for (uint64_t& w : g_pace_window) w = 0;
        g_pace_window_start_us = t;
    }
}
}  // namespace

void gl_swap() {
    apply_pending_interval();
    if (g_comp_draw) composite_overlay();
    const uint64_t swap_t0 = now_us();
    beat(kBeatGlSwap, "swap");
    vglSwapBuffers(GL_FALSE);
    beat(kBeatGlSwap, "swapped");
    {
        const uint64_t d = now_us() - swap_t0;
        g_swap_sum_us += d;
        g_swap_n++;
        if (d > g_swap_max_us) g_swap_max_us = d;
    }
    pace_note();   // after the swap returned: with the display queue full that is when a buffer came free, i.e. the display's beat
}
void gl_set_vsync(bool on) { gl_set_present_interval(on ? 1 : 0); }
void gl_pace_stats(PaceStats* out) {
    if (!out) return;
    out->v0 = g_bins[0].load(std::memory_order_relaxed);
    out->v1 = g_bins[1].load(std::memory_order_relaxed);
    out->v2 = g_bins[2].load(std::memory_order_relaxed);
    out->v3 = g_bins[3].load(std::memory_order_relaxed);
    out->v4 = g_bins[4].load(std::memory_order_relaxed);
    out->interval = g_present_interval.load(std::memory_order_relaxed);
}
bool gl_stream_stats(uint32_t out6[6]) {
    if (!out6 || !g_gl_ready.load(std::memory_order_acquire)) return false;
    vglGetStreamArenaStats(out6);
    return true;
}
bool gl_drawcache_stats(uint32_t out4[4]) {
    if (!out4 || !g_gl_ready.load(std::memory_order_acquire)) return false;
    uint32_t raw[8] = {};
    vglGetDrawCacheStats(raw);
    out4[0] = raw[2];
    out4[1] = raw[3];
    out4[2] = raw[4];
    out4[3] = raw[5];
    return true;
}
// vitaGL keeps one swap interval for the display queue thread (vsync_interval, sceDisplayWaitVblankStartMulti(interval) after each
// frame is put on screen); defer the vitaGL call to gl_swap() so calling from Core 0 never races with Core 1.
void gl_set_present_interval(int vblanks) {
    if (vblanks < 0) vblanks = 0;
    if (vblanks > 2) vblanks = 2;
    g_present_interval.store(vblanks, std::memory_order_relaxed);
    g_wanted_interval.store(vblanks, std::memory_order_release);
}
void gl_shutdown() {
    // vitaGL (e119b3e) has no vglEnd(); resources are reclaimed when the process exits.
    logf("GL: shutdown requested (vitaGL cannot be torn down; freed at process exit)");
    g_gl_ready.store(false, std::memory_order_release);
    g_gl_thread_id.store(-1, std::memory_order_release);
}
void* gl_get_proc(const char* name) { return vglGetProcAddress(name); }
void gl_set_overlay_composite(GlOverlayFn draw, GlOverlayVersionFn version, const char* vertex_shader, const char* fragment_shader,
                              void (*lost)()) {
    g_comp_src[0] = vertex_shader;
    g_comp_src[1] = fragment_shader;
    g_comp_lost = lost;
    g_comp_version = version;
    g_comp_draw = draw;
}
void gl_set_overlay(GlOverlayFn fn) {
    g_overlay = fn;
    if (g_gl_ready) vglSetDisplayCallback(fn ? display_cb : nullptr);
}

}  // namespace plat
