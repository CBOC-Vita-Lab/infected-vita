#include "app_iso.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exception>
#include <filesystem>
#include <memory>

#if defined(__vita__)
#include <psp2/io/stat.h>
#include "psp_livearea_autogen.h"
#else
#include <sys/stat.h>
#endif

#include "app_boot_art.h"
#include "app_config.h"
#include "app_ui.h"
#include "platform.h"
#include "sha256_stream.h"

#include "kernel/iso_image.hpp"
#include "profile.hpp"
#include "psprecomp/sha256.hpp"

#ifndef INFECTED_VITA_TITLEID
#define INFECTED_VITA_TITLEID "INFC00001"
#endif

namespace app {
namespace {

constexpr const char* kVerifyStampRel = "art/boot_verify.ver";

#if defined(__vita__)
bool stat_iso(const char* path, uint64_t* out_size, int64_t* out_mtime) {
    SceIoStat st{};
    if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size < 0) return false;
    *out_size = static_cast<uint64_t>(st.st_size);
    const SceDateTime& m = st.st_mtime;
    const int64_t packed =
        ((((((static_cast<int64_t>(m.year) * 16 + m.month) * 32 + m.day) * 32 + m.hour) * 64 + m.minute) * 64 + m.second) * 1000000LL) +
        static_cast<int64_t>(m.microsecond);
    *out_mtime = packed;
    return true;
}
#else
bool stat_iso(const char* path, uint64_t* out_size, int64_t* out_mtime) {
    struct stat st{};
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) return false;
    *out_size = static_cast<uint64_t>(st.st_size);
    *out_mtime = static_cast<int64_t>(st.st_mtime);
    return true;
}
#endif

bool verify_stamp_matches(uint64_t iso_size, int64_t iso_mtime, uint32_t boot_size, const std::string& expected_sha256) {
    void* data = nullptr;
    size_t size = 0;
    if (!plat::file_read_all(plat::Root::Data, kVerifyStampRel, &data, &size)) return false;
    std::string text(static_cast<const char*>(data), size);
    free(data);
    unsigned long long s_iso_sz = 0;
    long long s_iso_mt = 0;
    unsigned s_boot_sz = 0;
    char s_sha[80] = {};
    return sscanf(text.c_str(), "INFC_VER1 %llu %lld %u %79s", &s_iso_sz, &s_iso_mt, &s_boot_sz, s_sha) == 4 &&
           s_iso_sz == (unsigned long long)iso_size &&
           s_iso_mt == (long long)iso_mtime &&
           s_boot_sz == (unsigned)boot_size &&
           expected_sha256 == s_sha;
}

void write_verify_stamp(uint64_t iso_size, int64_t iso_mtime, uint32_t boot_size, const std::string& expected_sha256) {
    char buf[192];
    const int n = snprintf(buf, sizeof(buf), "INFC_VER1 %llu %lld %u %s\n",
                           (unsigned long long)iso_size, (long long)iso_mtime, (unsigned)boot_size, expected_sha256.c_str());
    if (n > 0) {
        plat::dir_make(plat::Root::Data, "art");
        plat::file_write_all(plat::Root::Data, kVerifyStampRel, buf, (size_t)n);
    }
}

}  // namespace

IsoCheck iso_check(const char* rel_path) {
    IsoCheck r;
    char full[256];
    plat::path_resolve_data_fallback(rel_path, full, sizeof(full));
    int64_t iso_mtime = 0;
    const bool found = stat_iso(full, &r.size, &iso_mtime);
    if (!found) {
        r.status = IsoStatus::Missing;
        r.message = "No disc image found.\nCopy your own Infected ISO (US version ULUS-10054, 1.02) into ux0:data/infected/ (or uma0:data/infected/) and start again.\nAny file name ending in .iso will do.";
        return r;
    }
    if (r.size < 64ull * 1024 * 1024) {
        r.status = IsoStatus::NotAnIso;
        char buf[200];
        snprintf(buf, sizeof(buf), "%s is only %llu bytes: not a complete UMD image.", full, (unsigned long long)r.size);
        r.message = buf;
        return r;
    }

    ui::boot_line("Disc image: %s (%llu MiB)", full, (unsigned long long)(r.size >> 20));

    ui::loading_phase("Reading your game disc", 0.03f, 0.07f, false, 2.0f);
    // Open IsoImage once for BOOT.BIN + boot_art refresh.
    {
        std::unique_ptr<portablekit::IsoImage> iso;
        try {
            iso = std::make_unique<portablekit::IsoImage>(std::filesystem::path(full));
            const auto entry = iso->find("PSP_GAME/SYSDIR/BOOT.BIN");
            if (!entry || entry->directory) {
                r.status = IsoStatus::NoExecutable;
                r.message = std::string(full) + " is an ISO but has no PSP_GAME/SYSDIR/BOOT.BIN: not a PSP game disc (or the wrong game).";
                return r;
            }
            r.boot_bin.resize(entry->size);
            ui::boot_line("Reading PSP_GAME/SYSDIR/BOOT.BIN (%u KiB)", (unsigned)(entry->size / 1024));
            const size_t got = iso->read((uint64_t)entry->lba * portablekit::IsoImage::kSectorSize, {r.boot_bin.data(), r.boot_bin.size()});
            if (got != r.boot_bin.size()) {
                r.status = IsoStatus::Unreadable;
                r.message = std::string("Short read of BOOT.BIN from ") + full + " (the file is truncated or the memory card failed).";
                r.boot_bin.clear();
                return r;
            }
        } catch (const std::exception& e) {
            r.status = IsoStatus::NotAnIso;
            r.message = std::string("Cannot open ") + full + " as a PSP disc image: " + e.what();
            return r;
        }

        const std::string want = portablekit::game().executable_sha256;
        if (!cfg_bool("verify_boot_every_time", false) &&
            verify_stamp_matches(r.size, iso_mtime, (uint32_t)r.boot_bin.size(), want)) {
            r.boot_sha256 = want;
            plat::logf("iso: BOOT.BIN sha256 cached (%s; verify_boot_every_time=1 to re-hash)", want.c_str());
        } else {
            r.boot_sha256 = psprecomp::sha256_bytes({r.boot_bin.data(), r.boot_bin.size()});
            plat::logf("iso: BOOT.BIN sha256 %s (expected %s)", r.boot_sha256.c_str(), want.c_str());
            if (r.boot_sha256 != want) {
                r.status = IsoStatus::WrongExecutable;
                r.message = "The executable on the disc is not the one this build was generated from (Infected ULUS-10054 v1.02).\n"
                            "SHA-256 " + r.boot_sha256 + "\nexpected " + want;
                r.boot_bin.clear();
                return r;
            }
            write_verify_stamp(r.size, iso_mtime, (uint32_t)r.boot_bin.size(), want);
        }
        ui::boot_line("BOOT.BIN matches ULUS-10054 1.02 (sha256 %.16s...)", r.boot_sha256.c_str());
        boot_art::refresh_from_disc(*iso, r.size, iso_mtime);   // reuse already-open IsoImage
    }

#if defined(__vita__)
    if (cfg_bool("livearea_autogen", true)) {
        psp_livearea::ApplyOptions la_opts;
        la_opts.fallback_title_id = INFECTED_VITA_TITLEID;
        la_opts.data_dir = "ux0:data/infected";
        la_opts.enabled = true;
        la_opts.force = (cfg_str("livearea_autogen", "1") == "force");
        la_opts.compose.gate_border = {150, 28, 24};
        la_opts.log_fn = [](const char* msg) { plat::logf("%s", msg); };
        psp_livearea::apply_from_iso_if_needed(full, la_opts);
    }
#endif

    if (cfg_bool("verify_iso", false)) {
        ui::loading_phase("Checking your disc image", 0.07f, 0.14f, true, 0.0f, "Only because verify_iso is on in config.txt");
        FILE* f = fopen(full, "rb");
        if (!f) {
            r.status = IsoStatus::Unreadable;
            r.message = std::string("Cannot open ") + full + " for the hash check.";
            return r;
        }
        setvbuf(f, nullptr, _IONBF, 0);   // bypass newlib 1 KiB BUFSIZ for 1 MiB streaming reads
        Sha256 sha;
        std::vector<uint8_t> chunk(1 << 20);
        uint64_t done = 0;
        const uint64_t t0 = plat::now_us();
        for (;;) {
            size_t n = fread(chunk.data(), 1, chunk.size(), f);
            if (n > 0) {
                sha.update(chunk.data(), n);
                done += n;
                if ((done >> 20) % 8 == 0) {
                    char label[96];
                    snprintf(label, sizeof(label), "Checking the disc image: %llu of %llu MiB", (unsigned long long)(done >> 20), (unsigned long long)(r.size >> 20));
                    ui::boot_progress((float)((double)done / (double)r.size), label);
                    if (ui::loading_active()) {
                        char detail[64];
                        snprintf(detail, sizeof(detail), "%llu of %llu MiB", (unsigned long long)(done >> 20), (unsigned long long)(r.size >> 20));
                        ui::loading_progress((float)((double)done / (double)r.size), detail);
                    } else {
                        ui::present();
                    }
                }
            }
            if (n < chunk.size()) break;
        }
        const bool read_ok = (ferror(f) == 0) && (done == r.size);
        fclose(f);
        ui::boot_progress(-1.0f, "");
        if (!read_ok) {
            r.status = IsoStatus::Unreadable;
            r.message = std::string("Read error while checking ") + full + " (incomplete disc image read).";
            r.boot_bin.clear();
            return r;
        }
        r.image_sha256 = sha.hex_digest();
        plat::logf("iso: image sha256 %s (%llu bytes in %u s)", r.image_sha256.c_str(), (unsigned long long)done, (unsigned)((plat::now_us() - t0) / 1000000));
        const std::string expect = cfg_str("iso_sha256", "");
        if (!expect.empty() && expect != r.image_sha256) {
            r.status = IsoStatus::ImageHashMismatch;
            r.message = "The disc image hash does not match iso_sha256 in config.txt.\nSHA-256 " + r.image_sha256 + "\nexpected " + expect;
            r.boot_bin.clear();
            return r;
        }
        ui::boot_line("Disc image SHA-256 %.16s... %s", r.image_sha256.c_str(), expect.empty() ? "(no iso_sha256 to compare)" : "matches");
    }
    r.status = IsoStatus::Ok;
    return r;
}

}  // namespace app
