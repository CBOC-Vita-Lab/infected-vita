#include "app_boot_art.h"

#include <stdio.h>
#include <stdlib.h>

#include <exception>
#include <filesystem>
#include <string>
#include <vector>

#include "app_config.h"
#include "app_ui.h"
#include "boot_art_core.h"
#include "loading/loading_art.hpp"
#include "platform.h"

#include "kernel/iso_image.hpp"

namespace app::boot_art {
namespace {

constexpr const char* kCache = "art/boot_art.bin";
constexpr const char* kIsoStamp = "art/boot_art.iso";
constexpr const char* kBundled = "sce_sys/livearea/contents/bg.png";   // the package's LiveArea background (840x500)
constexpr size_t kMaxPng = 2u << 20;   // PIC1 is about 100-300 KiB on a PSP disc; anything over 2 MiB is not one

uint32_t g_shown_key = 0;
bool g_shown = false;
bool g_shown_cached = false;   // the cache file holds what is shown (false: shown from the disc before the title's data folder was known, or the bundled art)

bool iso_stamp_matches(uint64_t iso_size, int64_t iso_mtime, uint32_t key) {
    void* data = nullptr;
    size_t size = 0;
    if (!plat::file_read_all(plat::Root::Data, kIsoStamp, &data, &size)) return false;
    std::string text(static_cast<const char*>(data), size);
    free(data);
    unsigned long long s_size = 0;
    long long s_mtime = 0;
    unsigned s_key = 0;
    return sscanf(text.c_str(), "ART_ISO1 %llu %lld %x", &s_size, &s_mtime, &s_key) == 3 &&
           s_size == (unsigned long long)iso_size && s_mtime == (long long)iso_mtime && s_key == (unsigned)key;
}

void write_iso_stamp(uint64_t iso_size, int64_t iso_mtime, uint32_t key) {
    char buf[128];
    const int n = snprintf(buf, sizeof(buf), "ART_ISO1 %llu %lld %08x\n",
                           (unsigned long long)iso_size, (long long)iso_mtime, (unsigned)key);
    if (n > 0) {
        plat::dir_make(plat::Root::Data, "art");
        plat::file_write_all(plat::Root::Data, kIsoStamp, buf, (size_t)n);
    }
}

bool read_file(portablekit::IsoImage& iso, const char* path, std::vector<uint8_t>* out) {
    const auto entry = iso.find(path);
    if (!entry || entry->directory || entry->size == 0 || entry->size > kMaxPng) return false;
    out->resize(entry->size);
    const size_t got = iso.read((uint64_t)entry->lba * portablekit::IsoImage::kSectorSize, {out->data(), out->size()});
    if (got != out->size()) {
        out->clear();
        return false;
    }
    return true;
}

// The plate of the loading screen (PortableKit host/loading/loading_art.hpp): PIC1 enlarged with ICON0 on top, else ICON0 on a blurred
// copy of itself; dimmed and darker towards the bottom where the bar is. The text screens use the same picture.
void show(const Art& art) {
    namespace lo = portablekit::loading;
    std::vector<uint32_t> plate;
    lo::PlateSource source = lo::PlateSource::None;
    const lo::ImageView bg{art.bg.px.data(), art.bg.w, art.bg.h};
    const lo::ImageView icon{art.logo.px.data(), art.logo.w, art.logo.h};
    if (lo::make_plate(bg, icon, lo::ImageView{}, &plate, &source)) {
        ui::set_art(std::move(plate), lo::kW, lo::kH, source == lo::PlateSource::Pic1 && !art.logo.empty() ? 24 + art.logo.h : 0);
    } else {
        Image screen;
        int bottom = 0;
        compose(art, 55, &screen, &bottom);
        ui::set_art(std::move(screen.px), screen.w, screen.h, bottom);
    }
    g_shown = true;
    g_shown_key = art.key;
}

}  // namespace

static void refresh(portablekit::IsoImage& iso, uint64_t iso_size, int64_t iso_mtime);
static void show_bundled();

void load_cached() {
    if (!cfg_bool("ui_boot_art", true)) {
        plat::logf("boot art: off (ui_boot_art=0)");
        return;
    }
    void* data = nullptr;
    size_t size = 0;
    if (!plat::file_read_all(plat::Root::Data, kCache, &data, &size)) {   // the first start: the disc has to be read first
        show_bundled();
        return;
    }
    Art art;
    const bool ok = parse(static_cast<const uint8_t*>(data), size, &art);
    free(data);
    if (!ok) {
        plat::logf("boot art: %s is not usable, it will be made again from the disc", kCache);
        return;
    }
    show(art);
    g_shown_cached = true;
    plat::logf("boot art: from %s (%dx%d, logo %dx%d)", kCache, art.bg.w, art.bg.h, art.logo.w, art.logo.h);
}

// The first start (no cache yet): the port's own title art, the LiveArea background the package carries. Replaced as soon as the disc has been read.
static void show_bundled() {
    void* data = nullptr;
    size_t size = 0;
    if (!plat::file_read_all(plat::Root::App, kBundled, &data, &size)) return;
    Image img;
    const bool ok = decode_png(static_cast<const uint8_t*>(data), size, &img);
    free(data);
    if (!ok) return;
    namespace lo = portablekit::loading;
    std::vector<uint32_t> plate;
    if (!lo::make_plate(lo::ImageView{}, lo::ImageView{}, lo::ImageView{img.px.data(), img.w, img.h}, &plate)) return;
    ui::set_art(std::move(plate), lo::kW, lo::kH, 0);
    plat::logf("boot art: no cache yet, the package's own title art (%dx%d) is behind the loading bar", img.w, img.h);
}

void refresh_from_disc(const char* iso_path) {
    if (!cfg_bool("ui_boot_art", true)) return;
    try {
        portablekit::IsoImage iso{std::filesystem::path(iso_path)};
        refresh(iso, 0, 0);
    } catch (const std::exception& e) {
        plat::logf("boot art: the disc image could not be read for its pictures (%s)", e.what());
    }
}

void refresh_from_disc(portablekit::IsoImage& iso, uint64_t iso_size, int64_t iso_mtime) {
    if (!cfg_bool("ui_boot_art", true)) return;
    if (g_shown && g_shown_cached && iso_size > 0 && iso_stamp_matches(iso_size, iso_mtime, g_shown_key)) {
        plat::logf("boot art: the cached pictures are this disc's (stamp match)");
        return;
    }
    refresh(iso, iso_size, iso_mtime);
}

static void refresh(portablekit::IsoImage& iso, uint64_t iso_size, int64_t iso_mtime) {
    std::vector<uint8_t> pic1, icon0;
    const bool has_pic = read_file(iso, "PSP_GAME/PIC1.PNG", &pic1);
    const bool has_icon = read_file(iso, "PSP_GAME/ICON0.PNG", &icon0);
    if (!has_pic && !has_icon) {
        plat::logf("boot art: the disc has no PSP_GAME/PIC1.PNG or ICON0.PNG; the boot screen stays text only");
        return;
    }
    const uint32_t key = crc32(icon0.data(), icon0.size(), crc32(pic1.data(), pic1.size()));
    if (g_shown && g_shown_cached && g_shown_key == key) {
        if (iso_size > 0) write_iso_stamp(iso_size, iso_mtime, key);
        plat::logf("boot art: the cached pictures are this disc's");
        return;
    }
    Art art;
    const uint64_t t0 = plat::now_us();
    if (!build(pic1.data(), pic1.size(), icon0.data(), icon0.size(), 960, 544, &art)) {
        plat::logf("boot art: the pictures on the disc could not be decoded; the boot screen stays text only");
        return;
    }
    const std::vector<uint8_t> file = serialize(art);
    plat::dir_make(plat::Root::Data, "art");
    const bool saved = plat::file_write_all(plat::Root::Data, kCache, file.data(), file.size());
    show(art);
    g_shown_cached = saved;
    if (saved && iso_size > 0) write_iso_stamp(iso_size, iso_mtime, art.key);
    plat::logf("boot art: made from the disc in %u ms (PIC1 %s, ICON0 %s), %s %s", (unsigned)((plat::now_us() - t0) / 1000), has_pic ? "yes" : "no",
               has_icon ? "yes" : "no", saved ? "cached in" : "could NOT be cached in", kCache);
}

}  // namespace app::boot_art
