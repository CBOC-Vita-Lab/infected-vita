// app_boot_guard.h - crash-loop guard for the PS Vita port.
//
// Tracks consecutive unfinished startups in ux0:data/infected/boot_guard.txt.
// Each startup increments the attempt counter; once the first guest frame renders
// cleanly (boot_guard_mark_healthy()), the marker file is removed.
// If two or more consecutive boots fail before the first guest frame (attempts >= 2),
// boot_guard_begin() returns true (safe_mode) so app_main can revert risky graphics,
// clock, and Core-3 settings and log why.
#pragma once

#include <cstdint>

namespace app {

struct BootGuardState {
    uint32_t attempts = 0;   // consecutive unfinished boot attempts including this startup
    bool safe_mode = false;  // true when attempts >= 2
};

// Increments and persists the boot-attempt counter at startup.
// Must be called after plat::init() (and ideally after logging is ready).
// Returns true when safe_mode is entered (attempts >= 2).
bool boot_guard_begin(BootGuardState* out_state = nullptr);

// Clears the boot-attempt counter once the first guest frame renders cleanly.
// Safe to call from any thread or multiple times; only acts once.
void boot_guard_mark_healthy();

// Query current state without modifying disk state.
bool boot_guard_is_safe_mode();
uint32_t boot_guard_attempts();

}  // namespace app
