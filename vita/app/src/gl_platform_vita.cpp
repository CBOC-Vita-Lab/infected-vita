// gl_platform_vita.cpp - the Vita side of host/gpu/gl/gl_platform.h: the context is vitaGL (started by plat::gl_init, which the
// application calls early so the start-up screen can use it), the window is the Vita's screen and a frame ends with vglSwapBuffers.
//
// What vitaGL lacks (glp::Caps): no glBlendColor / CONSTANT_COLOR factors (GXM has no constant blend colour; the renderer builds
// those blends in the fragment shader instead), 4096 x 4096 maximum texture size.
#include "gpu/gl/gl_platform.h"

#include <string>

#include "app_config.h"
#include "platform.h"

extern "C" {
void vglStreamMarkDirty(const void* ptr, uint32_t bytes);
extern GLboolean vgl_stream_cached __attribute__((weak));
}

namespace portablekit::gpu::glp {
namespace {
Caps g_caps;
bool g_created = false;
}  // namespace

void scratch_mark_dirty(const void* ptr, std::size_t bytes) {
    if (ptr != nullptr && bytes != 0u) {
        vglStreamMarkDirty(ptr, static_cast<uint32_t>(bytes));
    }
}

bool has_cached_stream() noexcept {
    const GLboolean* volatile cached = &vgl_stream_cached;
    if (cached != nullptr) return *cached != GL_FALSE;
    uint32_t stats[6]{};
    return plat::gl_stream_stats(stats) && stats[0] != 0u;
}

Caps& caps() { return g_caps; }
bool has_window() { return true; }
void swap_buffers() { plat::gl_swap(); }

bool create_context(std::string& error) {
    if (g_created) return true;
    if (!plat::gl_is_ready()) {
        // Normally the application started vitaGL for its boot screen already; this is the fallback (bench modes).
        plat::GlParams p;
        p.msaa = (int)app::cfg_int("gl_msaa", 0);
        p.selective_msaa = app::cfg_bool("gl_selective_msaa", true);
        p.vsync = app::cfg_bool("gl_vsync", true);
        p.ram_pool_mib = (int)app::cfg_int("gl_ram_pool_mib", 40);
        p.circular_pool_mib = (int)app::cfg_int("gl_circular_pool_mib", 16);
        p.shark_opt_level = (int)app::cfg_int("gl_shark_opt", 3);
        p.shark_fastmath = app::cfg_bool("gl_shark_fastmath", true);
        p.shark_fastprecision = app::cfg_bool("gl_shark_fastprecision", true);
        p.shark_fastint = app::cfg_bool("gl_shark_fastint", true);
        p.rt_scenes_display = (int)app::cfg_int("gl_rt_scenes", 4);
        p.rt_scenes_fbo = (int)app::cfg_int("gl_rt_scenes_fbo", p.rt_scenes_display);
        p.vdm_ring_kib = (int)app::cfg_int("gl_vdm_ring_kib", 256);
        p.vertex_ring_kib = (int)app::cfg_int("gl_vertex_ring_kib", 2048);
        p.fragment_ring_kib = (int)app::cfg_int("gl_fragment_ring_kib", 1024);
        p.usse_ring_kib = (int)app::cfg_int("gl_usse_ring_kib", 64);
        p.shader_cache_dir = "shader_cache";
        if (!plat::gl_init(p)) {
            error = "plat::gl_init failed (see log.txt)";
            return false;
        }
    }
    const auto text = [](GLenum name) {
        const auto* value = reinterpret_cast<const char*>(glGetString(name));
        return value != nullptr ? std::string(value) : std::string();
    };
    g_caps.vendor = text(GL_VENDOR);
    g_caps.renderer = text(GL_RENDERER);
    g_caps.version = text(GL_VERSION);
    g_caps.blend_color = false;
    g_caps.blend_minmax = true;          // GXM has min/max blend functions and vitaGL maps glBlendEquation(GL_MIN/GL_MAX)
    g_caps.max_texture_size = 4096;
    g_caps.window_width = 960;
    g_caps.window_height = 544;
    g_caps.window_flip_y = true;         // vitaGL's display has GL's bottom-left origin; the targets keep PSP rows (row 0 = top at t = 0)
    g_caps.per_fbo_msaa = app::cfg_bool("gl_selective_msaa", true);  // vitaGL built with HAVE_ACCURATE_MSAA=1
    g_created = true;
    plat::logf("GL: %s | %s | %s", g_caps.vendor.c_str(), g_caps.renderer.c_str(), g_caps.version.c_str());
    return true;
}

void destroy_context() {
    plat::gl_shutdown();
    g_created = false;
}

}  // namespace portablekit::gpu::glp
