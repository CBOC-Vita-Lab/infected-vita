// Two-strike SceShaccCg shader crash sentinel.
//
// Zero disk I/O on shader cache hits or when uninitialized: only invoked around cold
// shark_compile_shader_extended() calls. If SceShaccCg hard-crashes while compiling an
// unseen shader:
//   Boot N:   writes compile.pending (<fnv1a64>), crashes before unlink.
//   Boot N+1: init() finds compile.pending, records strike 1 in suspect_shaders.txt, removes compile.pending.
//   Boot N+2: if the same shader crashes a second time, promotes it to bad_shaders.txt; subsequent boots
//             skip SceShaccCg cleanly (returning NULL so vitaGL falls back without crash-looping).

#include "shader_sentinel.h"

#if defined(__vita__)

#include "platform.h"

#include <psp2/io/fcntl.h>
#include <vitashark.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

extern "C" SceGxmProgram* __real_shark_compile_shader_extended(const char* src,
                                                               uint32_t* size,
                                                               shark_type type,
                                                               shark_opt opt,
                                                               int32_t use_fastmath,
                                                               int32_t use_fastprecision,
                                                               int32_t use_fastint);

namespace {

constexpr int kBadStrikes = 2;
constexpr size_t kMaxPersistedEntries = 256;

inline uint64_t hash_source(int shader_type, const char* src, uint32_t len) noexcept {
    uint64_t h = 14695981039346656037ull;
    const uint8_t t = static_cast<uint8_t>(shader_type & 0xFF);
    h ^= t;
    h *= 1099511628211ull;
    if (src) {
        for (uint32_t i = 0; i < len; ++i) {
            h ^= static_cast<uint8_t>(src[i]);
            h *= 1099511628211ull;
        }
    }
    return h;
}

class Sentinel {
public:
    void init(const char* cache_dir) {
        std::lock_guard<std::mutex> hold(mtx_);
        dir_ = cache_dir ? cache_dir : "";
        pending_path_ = dir_.empty() ? "" : (dir_ + "/compile.pending");
        suspect_path_ = dir_.empty() ? "" : (dir_ + "/suspect_shaders.txt");
        bad_path_ = dir_.empty() ? "" : (dir_ + "/bad_shaders.txt");
        bad_.clear();
        suspect_.clear();
        promoted_on_boot_ = 0;
        if (dir_.empty()) {
            enabled_.store(false, std::memory_order_release);
            return;
        }
        enabled_.store(true, std::memory_order_release);
        load_bad_locked();
        load_suspect_locked();

        if (FILE* pf = std::fopen(pending_path_.c_str(), "rb")) {
            char line[64] = {};
            if (std::fgets(line, sizeof(line), pf)) {
                unsigned long long h = 0;
                if (std::sscanf(line, "%llx", &h) == 1 && h != 0) {
                    const uint64_t key = static_cast<uint64_t>(h);
                    const int strikes = ++suspect_[key];
                    if (strikes >= kBadStrikes && bad_.insert(key).second) {
                        ++promoted_on_boot_;
                        save_bad_locked();
                    }
                    save_suspect_locked();
                }
            }
            std::fclose(pf);
            sceIoRemove(pending_path_.c_str());
        }
    }

    bool enabled() const noexcept { return enabled_.load(std::memory_order_acquire); }

    unsigned bad_count() const {
        std::lock_guard<std::mutex> hold(mtx_);
        return static_cast<unsigned>(bad_.size());
    }

    unsigned promoted_on_boot() const {
        std::lock_guard<std::mutex> hold(mtx_);
        return promoted_on_boot_;
    }

    // Returns false if the shader is already blacklisted (caller skips compilation with zero disk I/O).
    bool begin_compile(uint64_t key) {
        if (!enabled_.load(std::memory_order_acquire)) return true;
        std::lock_guard<std::mutex> hold(mtx_);
        if (bad_.find(key) != bad_.end()) return false;
        ++depth_;
        sceIoRemove(pending_path_.c_str());
        const SceUID fd = sceIoOpen(pending_path_.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (fd >= 0) {
            char buf[32];
            const int n = std::snprintf(buf, sizeof(buf), "%016llx\n", static_cast<unsigned long long>(key));
            if (n > 0) {
                (void)sceIoWrite(fd, buf, static_cast<SceSize>(n));
                (void)sceIoSyncByFd(fd, 0);
            }
            sceIoClose(fd);
        }
        return true;
    }

    void end_compile() {
        if (!enabled_.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> hold(mtx_);
        if (depth_ > 0) --depth_;
        if (depth_ == 0) sceIoRemove(pending_path_.c_str());
    }

private:
    void load_bad_locked() {
        FILE* f = std::fopen(bad_path_.c_str(), "rb");
        if (!f) return;
        char line[64];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long h = 0;
            if (std::sscanf(line, "%llx", &h) == 1 && h != 0) {
                bad_.insert(static_cast<uint64_t>(h));
            }
        }
        std::fclose(f);
    }

    void save_bad_locked() {
        if (bad_.size() > kMaxPersistedEntries) return;
        FILE* f = std::fopen(bad_path_.c_str(), "wb");
        if (!f) return;
        for (uint64_t h : bad_) {
            std::fprintf(f, "%016llx\n", static_cast<unsigned long long>(h));
        }
        std::fclose(f);
    }

    void load_suspect_locked() {
        FILE* f = std::fopen(suspect_path_.c_str(), "rb");
        if (!f) return;
        char line[64];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long h = 0;
            int n = 0;
            if (std::sscanf(line, "%llx %d", &h, &n) == 2 && h != 0 && n > 0) {
                suspect_[static_cast<uint64_t>(h)] = n;
            }
        }
        std::fclose(f);
    }

    void save_suspect_locked() {
        if (suspect_.size() > kMaxPersistedEntries) return;
        FILE* f = std::fopen(suspect_path_.c_str(), "wb");
        if (!f) return;
        for (const auto& kv : suspect_) {
            std::fprintf(f, "%016llx %d\n", static_cast<unsigned long long>(kv.first), kv.second);
        }
        std::fclose(f);
    }

    mutable std::mutex mtx_;
    std::atomic<bool> enabled_{false};
    int depth_ = 0;
    unsigned promoted_on_boot_ = 0;
    std::string dir_;
    std::string pending_path_;
    std::string suspect_path_;
    std::string bad_path_;
    std::unordered_set<uint64_t> bad_;
    std::unordered_map<uint64_t, int> suspect_;
};

Sentinel g_sentinel;

}  // namespace

namespace app::shader_sentinel {

void init(const char* cache_dir) {
    const char* env = std::getenv("INFECTED_SHADER_SENTINEL");
    if (env && *env == '0') return;
    g_sentinel.init(cache_dir);
    const unsigned bad = g_sentinel.bad_count();
    const unsigned promoted = g_sentinel.promoted_on_boot();
    if (bad > 0u || promoted > 0u) {
        plat::logf("shader_sentinel: active (%u blacklisted, %u newly promoted from previous crash)",
                   bad, promoted);
    }
}

}  // namespace app::shader_sentinel

extern "C" SceGxmProgram* __wrap_shark_compile_shader_extended(const char* src,
                                                               uint32_t* size,
                                                               shark_type type,
                                                               shark_opt opt,
                                                               int32_t use_fastmath,
                                                               int32_t use_fastprecision,
                                                               int32_t use_fastint) {
    bool armed = false;
    if (g_sentinel.enabled() && src != nullptr) {
        const uint32_t src_len = (size != nullptr && *size != 0u) ? *size : static_cast<uint32_t>(std::strlen(src));
        if (src_len > 0u) {
            const uint64_t key = hash_source(static_cast<int>(type), src, src_len);
            if (!g_sentinel.begin_compile(key)) {
                if (size != nullptr) *size = 0u;
                plat::logf("shader_sentinel: skipped blacklisted %s shader %016llx",
                           type == SHARK_FRAGMENT_SHADER ? "frag" : "vert",
                           static_cast<unsigned long long>(key));
                return nullptr;
            }
            armed = true;
        }
    }

    SceGxmProgram* const result =
        __real_shark_compile_shader_extended(src, size, type, opt, use_fastmath, use_fastprecision, use_fastint);
    if (armed) {
        g_sentinel.end_compile();
    }
    return result;
}

#else

namespace app::shader_sentinel {

void init(const char*) {}

}  // namespace app::shader_sentinel

#endif  // __vita__
