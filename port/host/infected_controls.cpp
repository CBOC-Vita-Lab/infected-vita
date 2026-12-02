#include "infected_controls.hpp"

#include "overlay/overlay_host.hpp"
#include "psprecomp/corpus_abi.hpp"
#include "psprecomp/exec.hpp"
#include "psprecomp/runtime.hpp"
#include "settings/port_settings.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace infected::controls {
namespace {

constexpr std::uint32_t kRamLo = 0x08800000u;
constexpr std::uint32_t kRamHi = 0x0A000000u;

constexpr std::uint32_t kWorldSingleton = 0x08AD0450u;
constexpr std::uint32_t kPausedMode = 0x08AACAFCu;
constexpr std::uint32_t kPlayerCtrlSingleton = 0x08ACE57Cu;
constexpr std::uint32_t kPlayerCtrlVtable = 0x08AD16E0u;
constexpr std::uint32_t kPlayerVtable = 0x08ACE3CCu;
constexpr std::uint32_t kCamLookAtVtable = 0x08ACDF20u;
constexpr std::uint32_t kMsgDoTickIdAddr = 0x08B2C560u;

constexpr std::uint32_t kPlayerCtrlHandleEvents = 0x088A45B8u;
constexpr std::uint32_t kCameraHandleEvents = 0x0880BE1Cu;
constexpr std::uint32_t kTurnPlayerFn = 0x08812F90u;
constexpr std::uint32_t kCycleTargetFn = 0x088A24DCu;

// Sentinel hook addresses in [0x08000000, 0x08804000): valid in exec.cpp's kinds table, outside g_lean_entry[],
// so registering them keeps g_lean_fast_ok == 1 (preserving the 256-entry L1 jalr cache across the entire game).
constexpr std::uint32_t kPlayerCtrlHookAddr = 0x08000100u;
constexpr std::uint32_t kCameraHookAddr = 0x08000104u;
constexpr std::uint32_t kPlayerCtrlVtableSlot = 0x08AD16F4u;
constexpr std::uint32_t kCameraVtableSlots[3] = {0x08ACDF30u, 0x08ACDF60u, 0x08ACDF98u};

inline bool in_ram(std::uint32_t a) noexcept {
    return a >= kRamLo && a < kRamHi - 0x600u && (a & 3u) == 0u;
}

inline bool in_ram_word(std::uint32_t a) noexcept {
    return a >= kRamLo && a <= kRamHi - 4u && (a & 3u) == 0u;
}

inline std::uint32_t rd32(std::uint32_t a) noexcept {
    std::uint32_t v = 0u;
    std::memcpy(&v, PK_GUEST_TO_HOST(a), 4u);
    return v;
}

inline float rdf(std::uint32_t a) noexcept {
    float v = 0.0f;
    std::memcpy(&v, PK_GUEST_TO_HOST(a), 4u);
    return v;
}

inline void wr32(std::uint32_t a, std::uint32_t v) noexcept {
    std::memcpy(PK_GUEST_TO_HOST(a), &v, 4u);
}

inline void wrf(std::uint32_t a, float v) noexcept {
    std::memcpy(PK_GUEST_TO_HOST(a), &v, 4u);
}

bool bot_or_script_active() noexcept {
    static const bool disabled =
        (std::getenv("INFECTED_BOT") != nullptr || std::getenv("INFECTED_PAD_SCRIPT") != nullptr);
    return disabled;
}

std::atomic<bool> g_hooks_installed{false};
std::atomic<bool> g_live_gameplay{false};
std::atomic<bool> g_unlocked_gameplay{false};

std::atomic<float> g_lx{0.0f};
std::atomic<float> g_ly{0.0f};
std::atomic<float> g_rx{0.0f};
std::atomic<float> g_ry{0.0f};
std::atomic<bool> g_fire_held{false};

std::atomic<float> g_pitch_bias_deg{0.0f};
std::atomic<std::uint32_t> g_last_cam{0u};

// Lock-on target cycle edge-trigger state (guest thread only).
bool g_flick_armed{true};
float g_flick_cooldown{0.0f};

bool live_gate() noexcept {
    return !bot_or_script_active() &&
           portablekit::port::control_layout() == portablekit::port::ControlLayout::Modern &&
           !portablekit::overlay_host::menu().is_open() &&
           is_live_gameplay();
}

float read_msg_dt(std::uint32_t msg) noexcept {
    const std::uint32_t dt_ptr = rd32(msg + 4u);
    if (!in_ram_word(dt_ptr)) return 0.0f;
    return std::clamp(rdf(dt_ptr), 0.0f, 0.1f);
}

void player_ctrl_wrapper(psprecomp::CorpusRuntime &, psprecomp::AllegrexContext &ctx) {
    static const psprecomp::LeanEntry original = psprecomp::exec_lean_entry(kPlayerCtrlHandleEvents);
    static const psprecomp::LeanEntry turn_fn = psprecomp::exec_lean_entry(kTurnPlayerFn);
    static const psprecomp::LeanEntry cycle_fn = psprecomp::exec_lean_entry(kCycleTargetFn);

    const std::uint32_t ctrl = ctx.gpr[4];
    const std::uint32_t msg = ctx.gpr[5];
    const std::uint32_t saved_ra = ctx.gpr[31];

    const bool is_tick = in_ram(ctrl) &&
                         rd32(ctrl + 4u) == kPlayerCtrlVtable &&
                         in_ram(msg) &&
                         rd32(msg) == rd32(kMsgDoTickIdAddr);
    const bool active = is_tick && live_gate();

    if (active && portablekit::port::auto_fire() && g_fire_held.load(std::memory_order_relaxed)) {
        wr32(ctrl + 0x1E4u, 0u);
    }

    if (original != nullptr) original();

    if (active) {
        const std::uint32_t player = rd32(ctrl + 0x258u);
        if (in_ram(player) && rd32(player + 0x14u) == kPlayerVtable) {
            const std::uint32_t lock_state = rd32(ctrl + 0x1F4u);
            const std::uint32_t flip_state = rd32(ctrl + 0x120u);
            const float dt = read_msg_dt(msg);

            const float lx = g_lx.load(std::memory_order_relaxed);
            const float ly = g_ly.load(std::memory_order_relaxed);
            const float rx = g_rx.load(std::memory_order_relaxed);

            if ((lock_state == 0u || lock_state == 3u) && flip_state == 0u) {
                if (std::fabs(rx) < 0.40f) g_flick_armed = true;
                g_flick_cooldown = 0.0f;

                // 1. Right Stick X -> Smooth Yaw Turning
                const float abs_rx = std::fabs(rx);
                const float rx_c = (rx >= 0.0f ? 1.0f : -1.0f) * (0.35f * abs_rx + 0.65f * rx * rx);
                static constexpr float kSensDegPerSec[4] = {125.0f, 190.0f, 260.0f, 340.0f};
                const std::uint8_t sens_idx = portablekit::port::aim_sensitivity_index();
                const float sens_deg_s = kSensDegPerSec[sens_idx < 4u ? sens_idx : 1u];

                if (std::fabs(rx_c) > 0.001f && dt > 0.0f && turn_fn != nullptr) {
                    const float delta_deg = -rx_c * sens_deg_s * dt;
                    const float orig_max_turn = rdf(player + 0x478u);
                    if (std::fabs(delta_deg) > orig_max_turn) {
                        wrf(player + 0x478u, std::fabs(delta_deg) + 1.0f);
                    }
                    const psprecomp::AllegrexContext saved = ctx;
                    ctx.gpr[4] = player;
                    ctx.fpr[12] = delta_deg;
                    turn_fn();
                    ctx = saved;
                    wrf(player + 0x478u, orig_max_turn);

                    const std::uint32_t cam = g_last_cam.load(std::memory_order_relaxed);
                    if (in_ram(cam) && rd32(cam + 4u) == kCamLookAtVtable) {
                        wrf(cam + 0xF8u, rdf(cam + 0xF8u) * 0.25f);
                        wrf(cam + 0x108u, 0.0f);
                    }
                }

                // 2. Left Stick -> True 360-degree Strafe + Move (analog speed)
                const float mag = std::hypotf(lx, ly);
                if (mag > 0.01f) {
                    const std::uint32_t rw_frame = rd32(player + 0x3Cu);
                    if (in_ram(rw_frame)) {
                        const float at_x = rdf(rw_frame + 0x30u);
                        const float at_z = rdf(rw_frame + 0x38u);
                        const float player_yaw = std::atan2(at_x, at_z);
                        const float move_angle = std::atan2(-lx, -ly) + player_yaw;
                        const float dx = std::sin(move_angle);
                        const float dz = std::cos(move_angle);

                        wrf(player + 0x460u, dx);
                        wrf(player + 0x464u, 0.0f);
                        wrf(player + 0x468u, dz);
                        wrf(player + 0x46Cu, -1.0f);

                        const float boost_speed = rdf(ctrl + 0xCCu);
                        if (boost_speed > 0.0f) {
                            wrf(player + 0x34Cu, boost_speed);
                        } else {
                            const float base_speed = rdf(ctrl + 0xD4u);
                            const float max_speed = rdf(player + 0x474u);
                            const float clamped_mag = std::min(1.0f, mag);
                            float desired_speed = base_speed * (0.35f + 0.65f * clamped_mag);
                            if (max_speed > 0.0f && desired_speed > max_speed) desired_speed = max_speed;
                            wrf(player + 0x34Cu, desired_speed);
                        }
                    }
                }
            } else if (lock_state == 1u) {
                if (g_flick_cooldown > 0.0f) {
                    g_flick_cooldown = std::max(0.0f, g_flick_cooldown - dt);
                }
                const float abs_rx = std::fabs(rx);
                if (abs_rx < 0.40f) {
                    g_flick_armed = true;
                } else if (g_flick_armed && abs_rx > 0.78f && g_flick_cooldown <= 0.0f && cycle_fn != nullptr) {
                    g_flick_armed = false;
                    g_flick_cooldown = 0.25f;
                    const psprecomp::AllegrexContext saved = ctx;
                    ctx.gpr[4] = ctrl;
                    cycle_fn();
                    ctx = saved;
                }
            } else {
                if (std::fabs(rx) < 0.40f) g_flick_armed = true;
            }
        }
    }

    ctx.pc = saved_ra;
}

void camera_handle_events_wrapper(psprecomp::CorpusRuntime &, psprecomp::AllegrexContext &ctx) {
    static const psprecomp::LeanEntry original = psprecomp::exec_lean_entry(kCameraHandleEvents);

    const std::uint32_t cam = ctx.gpr[4];
    const std::uint32_t msg = ctx.gpr[5];
    const std::uint32_t saved_ra = ctx.gpr[31];

    // CCameraLookAtPoint::HandleEvents drives f_0880B5F0 (which reads +0x170/+0x174) on iMsgDoTick (rd32(0x08B2C560)).
    const bool is_cam_tick = in_ram(cam) &&
                             rd32(cam + 4u) == kCamLookAtVtable &&
                             in_ram(msg) &&
                             rd32(msg) == rd32(kMsgDoTickIdAddr);
    if (is_cam_tick) g_last_cam.store(cam, std::memory_order_relaxed);

    if (is_cam_tick && live_gate()) {
        const float dt = read_msg_dt(msg);
        const float ry = g_ry.load(std::memory_order_relaxed);
        const float pitch_in = portablekit::port::invert_y() ? -ry : ry;

        float bias = g_pitch_bias_deg.load(std::memory_order_relaxed);
        if (dt > 0.0f && std::fabs(pitch_in) > 0.001f) {
            bias = std::clamp(bias + pitch_in * 75.0f * dt, -12.0f, 22.0f);
            g_pitch_bias_deg.store(bias, std::memory_order_relaxed);
        }

        const float orig_min = rdf(cam + 0x170u);
        const float orig_max = rdf(cam + 0x174u);
        wrf(cam + 0x170u, std::clamp(orig_min + bias, -10.0f, 65.0f));
        wrf(cam + 0x174u, std::clamp(orig_max + bias, -10.0f, 65.0f));

        if (original != nullptr) original();

        wrf(cam + 0x170u, orig_min);
        wrf(cam + 0x174u, orig_max);
    } else {
        if (original != nullptr) original();
    }

    ctx.pc = saved_ra;
}

} // namespace

void install(psprecomp::Runtime &runtime) {
    if (bot_or_script_active() ||
        !psprecomp::exec_have_lean_table() ||
        psprecomp::exec_lean_entry(kPlayerCtrlHandleEvents) == nullptr ||
        psprecomp::exec_lean_entry(kCameraHandleEvents) == nullptr ||
        psprecomp::exec_lean_entry(kTurnPlayerFn) == nullptr ||
        psprecomp::exec_lean_entry(kCycleTargetFn) == nullptr) {
        g_hooks_installed.store(false, std::memory_order_release);
        return;
    }

    auto &mem = runtime.memory();
    if (!mem.contains(kPlayerCtrlVtableSlot, 4u) || mem.load32(kPlayerCtrlVtableSlot) != kPlayerCtrlHandleEvents) {
        g_hooks_installed.store(false, std::memory_order_release);
        return;
    }

    // Patch only the vtable pointers to sentinel addresses outside g_lean_entry[] so g_lean_fast_ok stays 1.
    runtime.register_function(kPlayerCtrlHookAddr, &player_ctrl_wrapper, "infected_player_ctrl_handle_events");
    runtime.register_function(kCameraHookAddr, &camera_handle_events_wrapper, "infected_camera_handle_events");
    mem.store32(kPlayerCtrlVtableSlot, kPlayerCtrlHookAddr);
    for (std::uint32_t slot : kCameraVtableSlots) {
        if (mem.contains(slot, 4u) && mem.load32(slot) == kCameraHandleEvents) {
            mem.store32(slot, kCameraHookAddr);
        }
    }
    g_hooks_installed.store(true, std::memory_order_release);
}

void frame(psprecomp::Runtime &) {
    const std::uint32_t world = rd32(kWorldSingleton);
    const std::uint32_t paused_mode = rd32(kPausedMode);
    const std::uint32_t ctrl = rd32(kPlayerCtrlSingleton);
    const bool ctrl_ok = in_ram(ctrl) && rd32(ctrl + 4u) == kPlayerCtrlVtable;
    const std::uint32_t player = ctrl_ok ? rd32(ctrl + 0x258u) : 0u;
    const bool player_ok = in_ram(player) && rd32(player + 0x14u) == kPlayerVtable;

    const bool live = !bot_or_script_active() &&
                      in_ram(world) &&
                      paused_mode == 1u &&
                      ctrl_ok &&
                      player_ok;

    bool unlocked = false;
    if (live) {
        const std::uint32_t lock_state = rd32(ctrl + 0x1F4u);
        const std::uint32_t flip_state = rd32(ctrl + 0x120u);
        unlocked = (lock_state == 0u || lock_state == 3u) && flip_state == 0u;
    } else {
        g_pitch_bias_deg.store(0.0f, std::memory_order_relaxed);
    }

    if (portablekit::port::control_layout() != portablekit::port::ControlLayout::Modern) {
        g_pitch_bias_deg.store(0.0f, std::memory_order_relaxed);
    }

    g_live_gameplay.store(live, std::memory_order_release);
    g_unlocked_gameplay.store(unlocked, std::memory_order_release);
}

bool is_live_gameplay() noexcept {
    return g_live_gameplay.load(std::memory_order_acquire);
}

bool is_unlocked_gameplay() noexcept {
    return g_unlocked_gameplay.load(std::memory_order_acquire);
}

bool hooks_installed() noexcept {
    return g_hooks_installed.load(std::memory_order_acquire);
}

void set_live_input(float lx, float ly, float rx, float ry, bool fire_held) noexcept {
    g_lx.store(lx, std::memory_order_relaxed);
    g_ly.store(ly, std::memory_order_relaxed);
    g_rx.store(rx, std::memory_order_relaxed);
    g_ry.store(ry, std::memory_order_relaxed);
    g_fire_held.store(fire_held, std::memory_order_relaxed);
}

} // namespace infected::controls
