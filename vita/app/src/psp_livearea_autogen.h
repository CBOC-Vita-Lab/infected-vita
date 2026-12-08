#pragma once

// Universal On-Vita LiveArea & Home-Screen Bubble Auto-Generator for PSP Ports
// ============================================================================
// Generates SceShell-compliant 8-bit palette-indexed PNGs directly from the player's
// own PSP ISO (PSP_GAME/ICON0.PNG, PSP_GAME/PIC1.PNG, optional PSP_GAME/PIC0.PNG):
//   - icon0.png                      128 x 128  circular-safe Home bubble
//   - pic0.png                       960 x 544  widescreen launch splash
//   - livearea/contents/bg.png       840 x 500  LiveArea background
//   - livearea/contents/logo0.png    438 x 181  LiveArea logo frame
//   - livearea/contents/startup.png  280 x 158  rounded START gate (with tRNS alpha)
//   - livearea/contents/template.xml            psmobile LiveArea layout
//
// Zero retail artwork is shipped in the VPK or repository. On first boot on a PS Vita,
// apply_from_iso_if_needed() detects the shipped generic placeholder icon, composes the
// game's real bubble & LiveArea from the player's own ISO, writes them atomically to
// ur0:appmeta/<TITLE_ID>/ and ux0:app/<TITLE_ID>/sce_sys/, and notifies ScePromoterUtil
// so the PS Vita Home screen updates automatically (while never overwriting custom art).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if defined(PSP_LIVEAREA_WITH_ISO)
namespace portablekit {
class IsoImage;
}
#endif

namespace psp_livearea {

constexpr uint32_t kFormatVersion = 1;

struct AccentRgb {
    uint8_t r = 76;
    uint8_t g = 168;
    uint8_t b = 232;
};

struct ComposeOptions {
    AccentRgb gate_border = {76, 168, 232};  // Subtle border tint on startup.png gate
    int content_rev = 1;                     // Initial template.xml content-rev
};

struct BuiltAssets {
    std::vector<uint8_t> icon0_png;
    std::vector<uint8_t> pic0_png;
    std::vector<uint8_t> bg_png;
    std::vector<uint8_t> logo0_png;
    std::vector<uint8_t> startup_png;
    std::string template_xml;
};

struct ApplyOptions {
    const char* fallback_title_id = "PSPG00001";    // Used only if sceAppMgrAppParamGetString fails
    const char* data_dir = "ux0:data/pspgame";      // App data folder (stamp & staging live under <data_dir>/art/)
    bool enabled = true;                            // False when config sets livearea_autogen=0
    bool force = false;                             // True when config sets livearea_autogen=force
    ComposeOptions compose;
    void (*log_fn)(const char* msg) = nullptr;      // Optional logging callback
    const volatile bool* cancel = nullptr;          // Optional cancellation flag for background thread
};

struct ApplyResult {
    bool ran = false;
    bool ok = false;
    bool skipped_custom = false;
    bool skipped_uptodate = false;
    int meta_written = 0;   // Out of 6 files written to ur0:appmeta/<TITLE_ID>/
    int app_written = 0;    // Out of 6 files written to ux0:app/<TITLE_ID>/sce_sys/
    int promoter_rc = -1;
    unsigned elapsed_ms = 0;
};

// IEEE CRC-32 (used for PNG chunks, ISO art keys, and generic-icon detection).
uint32_t crc32(const void* data, size_t len, uint32_t seed = 0);

// Bump content-rev="N" -> content-rev="N+1" in a LiveArea template.xml buffer.
std::string bump_template_content_rev(const std::string& xml);

// Compose all five 8-bit indexed Vita PNGs + template.xml from raw PSP PNG bytes.
// Either icon0_png or pic1_png may be null/empty as long as at least one decodes cleanly.
// pic0_png is optional and used as a fallback title graphic if icon0_png is absent.
bool build_from_png_bytes(const uint8_t* icon0_png, size_t icon0_len,
                          const uint8_t* pic1_png, size_t pic1_len,
                          const uint8_t* pic0_png, size_t pic0_len,
                          BuiltAssets* out,
                          char* err, size_t err_cap,
                          const ComposeOptions& opts = ComposeOptions{});

#if defined(PSP_LIVEAREA_WITH_ISO)
// Read PSP_GAME/ICON0.PNG, PSP_GAME/PIC1.PNG, and optional PSP_GAME/PIC0.PNG from an
// already-open portablekit::IsoImage and compose all Vita LiveArea & bubble assets.
bool build_from_iso(portablekit::IsoImage& iso,
                    BuiltAssets* out,
                    uint32_t* out_source_crc,
                    char* err, size_t err_cap,
                    const ComposeOptions& opts = ComposeOptions{});

// Read PSP_GAME/ICON0.PNG, PSP_GAME/PIC1.PNG, and optional PSP_GAME/PIC0.PNG from a PSP ISO
// using portablekit::IsoImage and compose all Vita LiveArea & bubble assets.
bool build_from_iso(const char* iso_path,
                    BuiltAssets* out,
                    uint32_t* out_source_crc,
                    char* err, size_t err_cap,
                    const ComposeOptions& opts = ComposeOptions{});
#endif

#if defined(__vita__) && defined(PSP_LIVEAREA_WITH_ISO)
// Fast check (<1 ms) + atomic apply to ur0:appmeta/<TITLE_ID>/ and ux0:app/<TITLE_ID>/sce_sys/
// + ScePromoterUtil LiveArea refresh (link -lScePromoterUtil_stub_weak).
// Safe to call once right after the player's PSP ISO is verified on boot, or on a low-priority
// background thread. Never overwrites custom user-installed bubble artwork.
ApplyResult apply_from_iso_if_needed(const char* iso_path,
                                     const ApplyOptions& opts,
                                     portablekit::IsoImage* preopened_iso = nullptr);
#endif

}  // namespace psp_livearea
