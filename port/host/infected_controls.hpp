#pragma once

namespace psprecomp {
class Runtime;
}

namespace infected::controls {

void install(psprecomp::Runtime &runtime);
void frame(psprecomp::Runtime &runtime);
[[nodiscard]] bool is_live_gameplay() noexcept;
[[nodiscard]] bool is_unlocked_gameplay() noexcept;
[[nodiscard]] bool hooks_installed() noexcept;
[[nodiscard]] bool hook_drive_fresh() noexcept;
[[nodiscard]] bool hook_tick_fresh() noexcept;
[[nodiscard]] bool is_active_weapon_full_auto() noexcept;
[[nodiscard]] bool is_lock_without_target() noexcept;
void set_live_input(float lx, float ly, float rx, float ry) noexcept;

} // namespace infected::controls
