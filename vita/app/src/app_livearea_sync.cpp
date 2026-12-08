#include "app_livearea_sync.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <map>
#include <string>

#include "app_config.h"
#include "platform.h"

#if defined(__vita__)
#include <psp2/appmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#endif

#ifndef INFECTED_VITA_TITLEID
#define INFECTED_VITA_TITLEID "INFC00001"
#endif

namespace app::livearea_sync {
namespace {

constexpr const char* kStampRel = "art/livearea_sync.ver";
constexpr const char* kAppVerRel = "art/livearea_sync.appver";
constexpr const char* kAutogenStampRel = "art/livearea_autogen.stamp";
constexpr const char* kStampHeader = "# infected-livearea-sync 1";

constexpr std::array<uint32_t, 256> kCrc32Table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        t[i] = c;
    }
    return t;
}();
#if defined(__vita__)
constexpr size_t kMaxAssetBytes = 4u * 1024u * 1024u;
#endif

constexpr const char* kTrackedAssets[] = {
    "icon0.png",
    "pic0.png",
    "livearea/contents/bg.png",
    "livearea/contents/logo0.png",
    "livearea/contents/startup.png",
    "livearea/contents/template.xml",
};

struct StampEntry {
    uint32_t crc = 0;
    uint32_t size = 0;
};

bool valid_title_id(const char* id) {
    if (!id || strlen(id) != 9) return false;
    for (int i = 0; i < 9; i++) {
        const unsigned char c = (unsigned char)id[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

std::map<std::string, StampEntry> parse_stamp(const uint8_t* data, size_t size) {
    std::map<std::string, StampEntry> out;
    if (!data || size == 0) return out;
    const std::string text(reinterpret_cast<const char*>(data), size);
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;

        char rel[128] = {};
        unsigned int crc_val = 0;
        unsigned long sz_val = 0;
        if (sscanf(line.c_str(), "%127s %x %lu", rel, &crc_val, &sz_val) == 3) {
            out[rel] = StampEntry{static_cast<uint32_t>(crc_val), static_cast<uint32_t>(sz_val)};
        }
    }
    return out;
}

std::string format_stamp(const std::map<std::string, StampEntry>& entries) {
    std::string out = kStampHeader;
    out.push_back('\n');
    char buf[200];
    for (const auto& kv : entries) {
        const int n = snprintf(buf, sizeof(buf), "%s %08x %lu\n", kv.first.c_str(),
                               (unsigned int)kv.second.crc, (unsigned long)kv.second.size);
        if (n > 0) out.append(buf, (size_t)n);
    }
    return out;
}

bool matches_known(const char* rel, uint32_t crc, uint32_t size, const KnownHash* known, size_t known_count) {
    if (!known || known_count == 0) return false;
    for (size_t i = 0; i < known_count; i++) {
        if (known[i].rel && strcmp(known[i].rel, rel) == 0 && known[i].crc == crc && known[i].size == size) {
            return true;
        }
    }
    return false;
}

void log_msg(const SyncFs& fs, const char* msg) {
    if (fs.log) fs.log(fs.ctx, msg);
}

#if defined(__vita__)
bool vita_dir_exists(void*, const char* path) {
    SceIoStat st{};
    return sceIoGetstat(path, &st) >= 0 && SCE_S_ISDIR(st.st_mode);
}

bool vita_file_size(void*, const char* path, uint64_t* out_size) {
    SceIoStat st{};
    if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size < 0) return false;
    if (out_size) *out_size = static_cast<uint64_t>(st.st_size);
    return true;
}

bool vita_ensure_dir(void*, const char* path) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (tmp[0] != '\0' && tmp[strlen(tmp) - 1] != ':') sceIoMkdir(tmp, 0777);
            *p = '/';
        }
    }
    if (tmp[0] != '\0' && tmp[strlen(tmp) - 1] != ':') sceIoMkdir(tmp, 0777);
    return vita_dir_exists(nullptr, path);
}

bool vita_probe_writable(void*, const char* dir) {
    char probe[160];
    snprintf(probe, sizeof(probe), "%s/.infc-sync-probe", dir);
    const SceUID fd = sceIoOpen(probe, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return false;
    sceIoClose(fd);
    sceIoRemove(probe);
    return true;
}

bool vita_read_file(void*, const char* path, std::vector<uint8_t>* out) {
    out->clear();
    SceIoStat st{};
    if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > (uint64_t)kMaxAssetBytes) {
        return false;
    }
    const size_t total = (size_t)st.st_size;
    out->resize(total);
    if (total == 0) return true;
    const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        out->clear();
        return false;
    }
    size_t got = 0;
    while (got < total) {
        const size_t chunk = (total - got) > 65536u ? 65536u : (total - got);
        const int n = sceIoRead(fd, out->data() + got, (SceSize)chunk);
        if (n <= 0) break;
        got += (size_t)n;
    }
    sceIoClose(fd);
    if (got != total) {
        out->clear();
        return false;
    }
    return true;
}

bool vita_write_all(const char* path, const uint8_t* data, size_t size) {
    const SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return false;
    size_t done = 0;
    bool ok = true;
    while (done < size) {
        const size_t chunk = (size - done) > 65536u ? 65536u : (size - done);
        const int n = sceIoWrite(fd, data + done, (SceSize)chunk);
        if (n <= 0) {
            ok = false;
            break;
        }
        done += (size_t)n;
    }
    if (sceIoClose(fd) < 0) ok = false;
    return ok && done == size;
}

bool vita_replace_file(void*, const char* path, const uint8_t* data, size_t size) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (!vita_write_all(tmp, data, size)) {
        sceIoRemove(tmp);
        return false;
    }
    sceIoRemove(path);
    if (sceIoRename(tmp, path) >= 0) return true;
    const bool ok = vita_write_all(path, data, size);
    sceIoRemove(tmp);
    return ok;
}
#else
bool desktop_dir_exists(void*, const char*) { return false; }
bool desktop_ensure_dir(void*, const char*) { return false; }
bool desktop_probe_writable(void*, const char*) { return false; }
bool desktop_read_file(void*, const char*, std::vector<uint8_t>*) { return false; }
bool desktop_replace_file(void*, const char*, const uint8_t*, size_t) { return false; }
#endif

bool plat_read_stamp(void*, std::vector<uint8_t>* out) {
    out->clear();
    void* raw = nullptr;
    size_t sz = 0;
    if (!plat::file_read_all(plat::Root::Data, kStampRel, &raw, &sz)) return false;
    out->assign(static_cast<const uint8_t*>(raw), static_cast<const uint8_t*>(raw) + sz);
    free(raw);
    return true;
}

bool plat_write_stamp(void*, const uint8_t* data, size_t size) {
    plat::dir_make(plat::Root::Data, "art");
    return plat::file_write_all(plat::Root::Data, kStampRel, data, size);
}

void plat_log(void*, const char* msg) { plat::logf("%s", msg); }

}  // namespace

uint32_t crc32(const void* data, size_t size, uint32_t seed) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = ~seed;
    for (size_t i = 0; i < size; i++) {
        c = kCrc32Table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    }
    return ~c;
}

SyncReport sync_with_fs(const SyncFs& fs, const char* title_id, const KnownHash* known, size_t known_count) {
    SyncReport rep;
    if (!valid_title_id(title_id)) title_id = INFECTED_VITA_TITLEID;

    char meta_root[96];
    snprintf(meta_root, sizeof(meta_root), "ur0:appmeta/%s", title_id);

    if (!fs.dir_exists || !fs.dir_exists(fs.ctx, meta_root)) {
        rep.skipped = true;
        return rep;
    }

    std::vector<uint8_t> stamp_bytes;
    std::map<std::string, StampEntry> stamp;
    if (fs.read_stamp && fs.read_stamp(fs.ctx, &stamp_bytes)) {
        stamp = parse_stamp(stamp_bytes.data(), stamp_bytes.size());
    }

    constexpr size_t kTrackedCount = sizeof(kTrackedAssets) / sizeof(kTrackedAssets[0]);
    if (fs.file_size && stamp.size() >= kTrackedCount) {
        bool all_match = true;
        for (const char* rel : kTrackedAssets) {
            const auto it = stamp.find(rel);
            if (it == stamp.end()) {
                all_match = false;
                break;
            }
            char src_path[160];
            char dst_path[160];
            snprintf(src_path, sizeof(src_path), "app0:sce_sys/%s", rel);
            snprintf(dst_path, sizeof(dst_path), "%s/%s", meta_root, rel);
            uint64_t src_sz = 0;
            uint64_t dst_sz = 0;
            if (!fs.file_size(fs.ctx, src_path, &src_sz) || src_sz != it->second.size ||
                !fs.file_size(fs.ctx, dst_path, &dst_sz) || dst_sz != it->second.size) {
                all_match = false;
                break;
            }
        }
        if (all_match) {
            rep.meta_writable = true;
            rep.unchanged = static_cast<int>(kTrackedCount);
            char msg[192];
            snprintf(msg, sizeof(msg), "livearea sync (%s): up-to-date (fast-skip, %d assets)", title_id, rep.unchanged);
            log_msg(fs, msg);
            return rep;
        }
    }

    if (!fs.probe_writable || !fs.probe_writable(fs.ctx, meta_root)) {
        char msg[192];
        snprintf(msg, sizeof(msg), "livearea sync: %s is read-only; leaving shell art as installed", meta_root);
        log_msg(fs, msg);
        rep.meta_writable = false;
        rep.skipped = true;
        return rep;
    }
    rep.meta_writable = true;

    const std::map<std::string, StampEntry> orig_stamp = stamp;

    std::vector<uint8_t> src_buf;
    std::vector<uint8_t> dst_buf;

    for (const char* rel : kTrackedAssets) {
        char src_path[160];
        char dst_path[160];
        snprintf(src_path, sizeof(src_path), "app0:sce_sys/%s", rel);
        snprintf(dst_path, sizeof(dst_path), "%s/%s", meta_root, rel);

        if (!fs.read_file || !fs.read_file(fs.ctx, src_path, &src_buf)) {
            rep.missing_src++;
            continue;
        }
        const uint32_t src_crc = crc32(src_buf.data(), src_buf.size());
        const uint32_t src_size = (uint32_t)src_buf.size();

        const bool dst_exists = fs.read_file(fs.ctx, dst_path, &dst_buf);
        const uint32_t dst_crc = dst_exists ? crc32(dst_buf.data(), dst_buf.size()) : 0u;
        const uint32_t dst_size = dst_exists ? (uint32_t)dst_buf.size() : 0u;

        if (dst_exists && dst_crc == src_crc && dst_size == src_size) {
            rep.unchanged++;
            stamp[rel] = StampEntry{src_crc, src_size};
            continue;
        }

        bool safe_to_update = false;
        if (!dst_exists) {
            safe_to_update = true;
        } else {
            auto it = stamp.find(rel);
            if (it != stamp.end() && it->second.crc == dst_crc && it->second.size == dst_size) {
                safe_to_update = true;
            } else if (matches_known(rel, dst_crc, dst_size, known, known_count)) {
                safe_to_update = true;
            }
        }

        if (!safe_to_update) {
            rep.preserved_custom++;
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "livearea sync: preserving custom %s (crc %08x, %lu bytes)",
                     dst_path, (unsigned int)dst_crc, (unsigned long)dst_size);
            log_msg(fs, msg);
            continue;
        }

        // Ensure parent directory exists if syncing into livearea/contents/
        const char* slash = strrchr(dst_path, '/');
        if (slash && slash > dst_path) {
            std::string parent(dst_path, (size_t)(slash - dst_path));
            if (fs.ensure_dir && !fs.ensure_dir(fs.ctx, parent.c_str())) {
                rep.errors++;
                continue;
            }
        }

        if (fs.replace_file && fs.replace_file(fs.ctx, dst_path, src_buf.data(), src_buf.size())) {
            rep.updated++;
            stamp[rel] = StampEntry{src_crc, src_size};
        } else {
            rep.errors++;
        }
    }

    if (fs.write_stamp && (stamp.size() != orig_stamp.size() || !std::equal(
            stamp.begin(), stamp.end(), orig_stamp.begin(),
            [](const auto& a, const auto& b) {
                return a.first == b.first && a.second.crc == b.second.crc && a.second.size == b.second.size;
            }))) {
        const std::string text = format_stamp(stamp);
        fs.write_stamp(fs.ctx, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }

    char summary[224];
    snprintf(summary, sizeof(summary),
             "livearea sync (%s): updated=%d unchanged=%d custom_preserved=%d errors=%d",
             title_id, rep.updated, rep.unchanged, rep.preserved_custom, rep.errors);
    log_msg(fs, summary);
    return rep;
}

SyncReport sync(const SyncOptions& opts) {
    if (opts.check_config && !app::cfg_bool("livearea_sync", true)) {
        plat::logf("livearea sync: off (livearea_sync=0)");
        SyncReport r;
        r.skipped = true;
        return r;
    }

    if (plat::file_exists(plat::Root::Data, kAutogenStampRel)) {
        plat::logf("livearea sync: skipping (ISO-generated art stamp present)");
        SyncReport r;
        r.skipped = true;
        return r;
    }

    const char* title_id = opts.title_id;
#if defined(__vita__)
    char resolved_id[32] = {};
    if (!valid_title_id(title_id)) {
        if (sceAppMgrAppParamGetString(0, 12, resolved_id, sizeof(resolved_id)) >= 0 &&
            valid_title_id(resolved_id)) {
            title_id = resolved_id;
        } else {
            title_id = INFECTED_VITA_TITLEID;
        }
    }
#else
    if (!valid_title_id(title_id)) title_id = INFECTED_VITA_TITLEID;
#endif

    static constexpr const char kAppVer[] = INFECTED_VITA_TITLEID "|" __DATE__ "|" __TIME__;
    bool appver_match = false;
    {
        void* raw = nullptr;
        size_t sz = 0;
        if (plat::file_read_all(plat::Root::Data, kAppVerRel, &raw, &sz)) {
            appver_match = (sz == strlen(kAppVer) && memcmp(raw, kAppVer, sz) == 0);
            free(raw);
        }
    }

    SyncFs fs;
#if defined(__vita__)
    fs.dir_exists = &vita_dir_exists;
    fs.ensure_dir = &vita_ensure_dir;
    fs.probe_writable = &vita_probe_writable;
    fs.read_file = &vita_read_file;
    fs.replace_file = &vita_replace_file;
    if (appver_match) fs.file_size = &vita_file_size;
#else
    (void)appver_match;
    fs.dir_exists = &desktop_dir_exists;
    fs.ensure_dir = &desktop_ensure_dir;
    fs.probe_writable = &desktop_probe_writable;
    fs.read_file = &desktop_read_file;
    fs.replace_file = &desktop_replace_file;
#endif
    fs.read_stamp = &plat_read_stamp;
    fs.write_stamp = &plat_write_stamp;
    fs.log = &plat_log;

    SyncReport rep = sync_with_fs(fs, title_id, opts.known, opts.known_count);
    if (!appver_match && !rep.skipped && rep.errors == 0 && rep.meta_writable) {
        plat::dir_make(plat::Root::Data, "art");
        plat::file_write_all(plat::Root::Data, kAppVerRel, kAppVer, strlen(kAppVer));
    }
    return rep;
}

}  // namespace app::livearea_sync
