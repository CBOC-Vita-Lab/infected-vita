// app_livearea_sync.h - CRC-32 upgrade-safe ur0:appmeta/<TITLE_ID>/ synchronizer.
//
// When a VPK is upgraded in place (or assets in app0:sce_sys/ change), the PS Vita shell keeps cached
// bubble and LiveArea pictures in ur0:appmeta/<TITLE_ID>/. This module compares each file in
// ur0:appmeta/<TITLE_ID>/ against the previously-shipped CRC-32 recorded in ux0:data/infected/art/livearea_sync.ver
// (and an optional table of known prior CRCs):
//   - If ur0:appmeta matches app0:sce_sys: already current (records CRC if not yet stamped).
//   - If ur0:appmeta differs from app0:sce_sys AND matches a previously-shipped CRC-32: safely
//     updates ur0:appmeta from app0:sce_sys so upgrades refresh LiveArea without reinstalling.
//   - If ur0:appmeta differs from both app0:sce_sys and all known shipped CRCs: user custom art
//     is detected and NEVER clobbered.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <vector>

namespace app::livearea_sync {

struct KnownHash {
    const char* rel;    // relative to sce_sys/, e.g. "icon0.png"
    uint32_t crc;
    uint32_t size;
};

struct SyncReport {
    int updated = 0;
    int unchanged = 0;
    int preserved_custom = 0;
    int missing_src = 0;
    int errors = 0;
    bool meta_writable = false;
    bool skipped = false;
};

struct SyncOptions {
    const char* title_id = nullptr;       // nullptr -> app title id / "INFC00001"
    const KnownHash* known = nullptr;     // optional list of historical shipped CRCs
    size_t known_count = 0;
    bool check_config = true;             // honours config.txt livearea_sync=0
};

// Abstract filesystem hooks so the sync state machine can be unit-tested on host platforms.
struct SyncFs {
    void* ctx = nullptr;
    bool (*dir_exists)(void* ctx, const char* path) = nullptr;
    bool (*ensure_dir)(void* ctx, const char* path) = nullptr;
    bool (*probe_writable)(void* ctx, const char* dir) = nullptr;
    bool (*read_file)(void* ctx, const char* path, std::vector<uint8_t>* out) = nullptr;
    bool (*replace_file)(void* ctx, const char* path, const uint8_t* data, size_t size) = nullptr;
    bool (*read_stamp)(void* ctx, std::vector<uint8_t>* out) = nullptr;
    bool (*write_stamp)(void* ctx, const uint8_t* data, size_t size) = nullptr;
    void (*log)(void* ctx, const char* msg) = nullptr;
    bool (*file_size)(void* ctx, const char* path, uint64_t* out_size) = nullptr;
};

// Standard IEEE 802.3 CRC-32.
uint32_t crc32(const void* data, size_t size, uint32_t seed = 0);

// Runs the synchronizer against the real Vita paths (app0:sce_sys/ -> ur0:appmeta/<TITLE_ID>/).
// Safe no-op on desktop headless builds or read-only retail sandboxes.
SyncReport sync(const SyncOptions& opts = {});

// Runs the synchronizer against caller-provided filesystem hooks (used by sync() and host tests).
SyncReport sync_with_fs(const SyncFs& fs, const char* title_id, const KnownHash* known = nullptr, size_t known_count = 0);

}  // namespace app::livearea_sync
