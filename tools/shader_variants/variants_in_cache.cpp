// variants_in_cache: which of the GL renderer's program variants a shipped shader cache already holds.
//
//   variants_in_cache [--fp32] <shader_cache dir> <flags file or log> [...]   > variants.txt
//   variants_in_cache --aux <shader_cache dir>      the programs that are no variants (blit, overlay, post passes): exit status 1 when one
//                                                   that the default settings or the loading screen need is not in the cache
//
// The inputs are variant lists (one 0x... flags value per line) or renderer logs (lines "[gl] program ... flags 0x... linked"). A
// variant is kept when both its vertex and its fragment source hash (vitaGL's cache key: XXH3-64 of the raw source text, printed
// %016llX, zero padded) have a file under <dir>/v3/v/<XX>/ and <dir>/v3/f/<XX>/. Defaults to FP16 shaders (matching Vita's
// shader_fp16 = true); pass --fp32 to hash FP32 shader sources instead. The result is a list the renderer reads as the shipped list
// (<data>/shader_cache/variants.txt): the programs to link while the game boots, none of which needs the shader compiler.
// Written to stdout in the list's format; counts go to stderr.
//
// Build (from the PortableKit checkout):
//   g++ -O2 -std=c++20 -IPortableKit/host/gpu/gl -IPortableKit/third_party \
//       -DXXH_INLINE_ALL proj/tools/shader_variants/variants_in_cache.cpp PortableKit/host/gpu/gl/gl_shaders.cpp -o variants_in_cache
#include "gl_shaders.hpp"
#include "xxhash/xxhash.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

static bool cached(const std::string &root, char kind, const std::string &source) {
    const unsigned long long hash = XXH3_64bits(source.data(), source.size());
    char name[64];
    std::snprintf(name, sizeof name, "%016llX", hash);
    char folder[8];
    std::snprintf(folder, sizeof folder, "%02X", static_cast<unsigned>(hash >> 56u));
    return std::filesystem::exists(std::filesystem::path(root) / "v3" / std::string(1, kind) / folder / (std::string(name) + ".gxp"));
}

// The programs beside the variants, as the Vita build makes them (FP16). The enlargements of a picture the CPU shows directly and the
// developer option gl_fxaa_quality=high may be missing: the plain filter, or no FXAA, then stands in.
static int check_aux(const std::string &root) {
    using namespace portablekit::gpu::glsl;
    struct Aux { const char *name; bool needed; std::string vertex, fragment; };
    const Aux list[] = {
        {"blit (also the loading, status and error screens)", true, blit_vertex_source(), blit_fragment_source(true)},
        {"overlay (settings menu, counter)", true, ui_vertex_source(true), ui_fragment_source(true)},
        {"fxaa-fast", true, fxaa_fast_vertex_source(), fxaa_fast_fragment_source(true)},
        {"sharpen and deband", true, sharpen_vertex_source(true), sharpen_fragment_source(true)},
        {"fxaa high", false, blit_vertex_source(), fxaa_fragment_source(true)},
        {"bicubic", false, blit_vertex_source(), bicubic_fragment_source(true)},
        {"easu", false, blit_vertex_source(), easu_fragment_source(true)},
    };
    int missing = 0;
    for (const Aux &p : list) {
        const bool have = cached(root, 'v', p.vertex) && cached(root, 'f', p.fragment);
        std::printf("%s %s\n", have ? "in the cache:" : p.needed ? "MISSING:" : "not in the cache (done without):", p.name);
        missing += !have && p.needed;
    }
    return missing != 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && std::string(argv[1]) == "--aux") return check_aux(argv[2]);
    bool fp16 = true;
    std::vector<const char *> pos;
    pos.reserve(static_cast<std::size_t>(argc));
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--fp32") {
            fp16 = false;
        } else if (arg == "--fp16") {
            fp16 = true;
        } else {
            pos.push_back(argv[i]);
        }
    }
    if (pos.size() < 2) {
        std::fprintf(stderr, "usage: %s [--fp32] <shader_cache dir> <flags file or log> [...]\n", argv[0]);
        return 2;
    }
    const std::string root = pos[0];
    std::vector<std::uint32_t> order;
    std::set<std::uint32_t> seen;
    for (std::size_t i = 1; i < pos.size(); ++i) {
        std::ifstream in(pos[i]);
        std::string line;
        while (std::getline(in, line)) {
            std::size_t at = line.find(" flags 0x");
            std::uint32_t flags = 0;
            if (at != std::string::npos) {
                flags = static_cast<std::uint32_t>(std::strtoul(line.c_str() + at + 7, nullptr, 16));
            } else if (line.rfind("0x", 0) == 0) {
                flags = static_cast<std::uint32_t>(std::strtoul(line.c_str(), nullptr, 16));
            } else {
                continue;
            }
            if (line.find("FAILED") != std::string::npos) continue;
            if (seen.insert(flags).second) order.push_back(flags);
        }
    }
    std::size_t kept = 0;
    std::printf("# portablekit-gl-variants 1\n");
    for (const std::uint32_t flags : order) {
        if (cached(root, 'v', portablekit::gpu::glsl::vertex_source(flags, fp16)) &&
            cached(root, 'f', portablekit::gpu::glsl::fragment_source(flags, fp16))) {
            std::printf("0x%x\n", static_cast<unsigned>(flags));
            ++kept;
        }
    }
    std::fprintf(stderr, "%zu of %zu variants are in the cache (%s)\n", kept, order.size(), fp16 ? "fp16" : "fp32");
    return 0;
}
