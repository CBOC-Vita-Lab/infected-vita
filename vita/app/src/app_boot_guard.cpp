#include "app_boot_guard.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "platform.h"

namespace app {
namespace {

constexpr const char kGuardFile[] = "boot_guard.txt";
constexpr uint32_t kSafeModeThreshold = 2u;   // this start included
constexpr uint32_t kSlowRunsThreshold = 3u;   // starts in a row that ended inside the first compile

std::atomic<bool> g_begun{false};
std::atomic<bool> g_healthy{false};
std::atomic<bool> g_safe_mode{false};
std::atomic<uint32_t> g_attempts{0};
std::atomic<uint32_t> g_slow_runs{0};
std::atomic<bool> g_in_slow{false};

// The number after `key` ("attempts=" / "slow="), 0 when absent.
uint32_t parse_count(const char* text, size_t len, const char* key) {
    if (!text) return 0;
    const size_t key_len = strlen(key);
    for (size_t i = 0; i + key_len <= len; ++i) {
        if ((i != 0 && text[i - 1] != '\n') || memcmp(text + i, key, key_len) != 0) continue;
        uint32_t v = 0;
        for (size_t j = i + key_len; j < len && text[j] >= '0' && text[j] <= '9' && v <= 1000u; ++j) v = v * 10u + (uint32_t)(text[j] - '0');
        return v > 1000u ? 1000u : v;
    }
    return 0;
}

void write_marker(uint32_t attempts, uint32_t slow) {
    char buf[64];
    const int n = snprintf(buf, sizeof(buf), "attempts=%u\nslow=%u\n", (unsigned)attempts, (unsigned)slow);
    if (n > 0 && !plat::file_write_all(plat::Root::Data, kGuardFile, buf, static_cast<size_t>(n)))
        plat::logf("boot_guard: warning: failed to write %s", kGuardFile);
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

    uint32_t prev = 0, slow = 0;
    void* raw = nullptr;
    size_t raw_size = 0;
    if (plat::file_read_all(plat::Root::Data, kGuardFile, &raw, &raw_size)) {
        prev = parse_count(static_cast<const char*>(raw), raw_size, "attempts=");
        slow = parse_count(static_cast<const char*>(raw), raw_size, "slow=");
        free(raw);
    }

    const uint32_t attempts = prev + 1u;
    const bool safe_mode = attempts >= kSafeModeThreshold || slow >= kSlowRunsThreshold;
    g_slow_runs.store(slow, std::memory_order_release);
    write_marker(attempts, slow);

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

void boot_guard_slow_begin() {
    if (!g_begun.load(std::memory_order_acquire) || g_healthy.load(std::memory_order_acquire)) return;
    if (g_in_slow.exchange(true, std::memory_order_acq_rel)) return;
    write_marker(g_attempts.load() - 1u, g_slow_runs.load() + 1u);
}

void boot_guard_slow_end() {
    if (!g_in_slow.exchange(false, std::memory_order_acq_rel) || g_healthy.load(std::memory_order_acquire)) return;
    write_marker(g_attempts.load(), g_slow_runs.load());
}

bool boot_guard_is_safe_mode() {
    return g_safe_mode.load(std::memory_order_acquire);
}

uint32_t boot_guard_attempts() {
    return g_attempts.load(std::memory_order_acquire);
}

}  // namespace app
