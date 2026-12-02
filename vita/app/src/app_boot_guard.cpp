#include "app_boot_guard.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "platform.h"

namespace app {
namespace {

constexpr const char kGuardFile[] = "boot_guard.txt";
constexpr uint32_t kSafeModeThreshold = 2u;

std::atomic<bool> g_begun{false};
std::atomic<bool> g_healthy{false};
std::atomic<bool> g_safe_mode{false};
std::atomic<uint32_t> g_attempts{0};

uint32_t parse_attempts(const char* text, size_t len) {
    if (!text || len == 0) return 0;
    const char* p = text;
    const char* end = text + len;
    // Accept "attempts=<N>" or a bare unsigned integer "<N>".
    const char* key = "attempts=";
    const size_t key_len = strlen(key);
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
        if (p >= end) break;
        if ((size_t)(end - p) >= key_len && memcmp(p, key, key_len) == 0) {
            p += key_len;
            break;
        }
        if (*p >= '0' && *p <= '9') break;
        while (p < end && *p != '\n') ++p;
    }
    if (p >= end) return 0;
    char buf[32];
    size_t n = 0;
    while (p < end && *p >= '0' && *p <= '9' && n + 1 < sizeof(buf)) {
        buf[n++] = *p++;
    }
    buf[n] = '\0';
    if (n == 0) return 0;
    const unsigned long val = strtoul(buf, nullptr, 10);
    return val > 1000ul ? 1000u : static_cast<uint32_t>(val);
}

}  // namespace

bool boot_guard_begin(BootGuardState* out_state) {
    if (g_begun.exchange(true, std::memory_order_acq_rel)) {
        if (out_state) {
            out_state->attempts = g_attempts.load(std::memory_order_acquire);
            out_state->safe_mode = g_safe_mode.load(std::memory_order_acquire);
        }
        return g_safe_mode.load(std::memory_order_acquire);
    }

    uint32_t prev = 0;
    void* raw = nullptr;
    size_t raw_size = 0;
    if (plat::file_read_all(plat::Root::Data, kGuardFile, &raw, &raw_size)) {
        prev = parse_attempts(static_cast<const char*>(raw), raw_size);
        free(raw);
    }

    const uint32_t attempts = prev + 1u;
    const bool safe_mode = attempts >= kSafeModeThreshold;

    char buf[64];
    const int n = snprintf(buf, sizeof(buf), "attempts=%u\n", (unsigned)attempts);
    if (n > 0) {
        if (!plat::file_write_all(plat::Root::Data, kGuardFile, buf, static_cast<size_t>(n))) {
            plat::logf("boot_guard: warning: failed to write %s", kGuardFile);
        }
    }

    g_attempts.store(attempts, std::memory_order_release);
    g_safe_mode.store(safe_mode, std::memory_order_release);
    g_healthy.store(false, std::memory_order_release);

    if (safe_mode) {
        plat::logf("boot_guard: %u consecutive unfinished boot attempts detected -> SAFE MODE enabled (reverting risky graphics/clock settings)",
                   (unsigned)attempts);
    } else {
        plat::logf("boot_guard: startup attempt %u (marker %s written)", (unsigned)attempts, kGuardFile);
    }

    if (out_state) {
        out_state->attempts = attempts;
        out_state->safe_mode = safe_mode;
    }
    return safe_mode;
}

void boot_guard_mark_healthy() {
    if (g_healthy.exchange(true, std::memory_order_acq_rel)) return;
    const uint32_t attempts = g_attempts.load(std::memory_order_acquire);
    if (plat::file_exists(plat::Root::Data, kGuardFile)) {
        if (plat::file_remove(plat::Root::Data, kGuardFile)) {
            plat::logf("boot_guard: first guest frame healthy after %u attempt(s); cleared %s", (unsigned)attempts, kGuardFile);
        } else {
            plat::logf("boot_guard: warning: could not remove %s", kGuardFile);
        }
    }
}

bool boot_guard_is_safe_mode() {
    return g_safe_mode.load(std::memory_order_acquire);
}

uint32_t boot_guard_attempts() {
    return g_attempts.load(std::memory_order_acquire);
}

}  // namespace app
