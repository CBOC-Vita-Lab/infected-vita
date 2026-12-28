#include "infected_controls.hpp"

#include "overlay/overlay_host.hpp"
#include "perf/fast_clock.hpp"
#include "psprecomp/corpus_abi.hpp"
#include "psprecomp/exec.hpp"
#include "psprecomp/runtime.hpp"
#include "settings/port_settings.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
constexpr std::uint32_t kCamLookAtVtable = 0x08ACDF4Cu;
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
std::atomic<bool> g_active_weapon_full_auto{false};
// Last time/frame the twin-stick hook really drove the player (unlocked) or ticked (any live gameplay, including lock-on).
// The PSP stick is only zeroed while drive is fresh; pad_layout uses solid Cross only when the active weapon is confirmed
// full-auto (e.g. MP5/Chainsaw) and otherwise pulses Cross cleanly so semi-auto weapons (Pistol/Shotgun) fire on release.
std::atomic<bool> g_drive_ever{false};
std::atomic<std::uint32_t> g_drive_ms{0u};
std::atomic<std::uint32_t> g_frame_seq{1u};
std::atomic<std::uint32_t> g_drive_frame{0u};
std::atomic<bool> g_tick_ever{false};
std::atomic<std::uint32_t> g_tick_ms{0u};
std::atomic<std::uint32_t> g_tick_frame{0u};

std::uint32_t fast_ms_u32() noexcept {
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            portablekit::fast_clock::now().time_since_epoch())
            .count());
}

psprecomp::LeanEntry g_orig_ctrl = nullptr;
psprecomp::LeanEntry g_orig_cam = nullptr;
psprecomp::LeanEntry g_turn_fn = nullptr;
psprecomp::LeanEntry g_cycle_fn = nullptr;

inline void call_guest_fast_or_dispatch(psprecomp::LeanEntry fast_fn, std::uint32_t pc) {
    if (fast_fn != nullptr) fast_fn();
    else pk_guest_call(pc);
}

std::atomic<float> g_pitch_bias_deg{0.0f};
std::atomic<std::uint32_t> g_last_cam{0u};
std::atomic<bool> g_last_unlocked{false};

// Lock-on target cycle edge-trigger & pitch auto-center idle state (guest thread only).
bool g_flick_armed{true};
float g_flick_cooldown{0.0f};
float g_pitch_idle_s{0.0f};

constexpr std::uint32_t kFreshFrames = 2u;
constexpr float kPitchMinDeg = -10.0f;
constexpr float kPitchMaxDeg = 65.0f;
constexpr float kPitchBiasMaxDeg = 22.0f;
constexpr float kPitchSensScale = 0.55f;

inline float aim_curve(float v) noexcept {
    const float av = std::fabs(v);
    return (v >= 0.0f ? 1.0f : -1.0f) * (0.55f * av + 0.45f * v * v);
}

inline float aim_sens_deg_per_sec() noexcept {
    static constexpr float kSensDegPerSec[10] = {95.0f, 125.0f, 155.0f, 190.0f, 225.0f, 260.0f, 295.0f, 330.0f, 365.0f, 405.0f};
    const std::uint8_t sens_idx = portablekit::port::aim_sensitivity_index();
    return kSensDegPerSec[sens_idx < 10u ? sens_idx : 3u];
}

inline bool is_ctrl_unlocked(std::uint32_t ctrl) noexcept {
    const std::uint32_t lock_state = rd32(ctrl + 0x1F4u);
    const std::uint32_t flip_state = rd32(ctrl + 0x120u);
    return (lock_state == 0u || lock_state == 3u) && flip_state == 0u;
}

// Read-only mirror of f_08812B68(player, slot) + f_088A0904's *(weapon + 0x68) check.
// Returns true ONLY for full-auto/continuous weapons (MP5, Chainsaw) where *(weapon + 0x68) == 0.
// Semi-auto weapons (Pistol, Shotgun) have *(weapon + 0x68) != 0 and prime on press (f_088A0904)
// then fire on trigger release (f_088A0BDC), so they must receive clean down/up pulses on R hold.
bool query_weapon_full_auto(std::uint32_t ctrl, std::uint32_t player, std::int32_t *out_slot = nullptr) noexcept {
    const std::int32_t slot = static_cast<std::int32_t>(rd32(ctrl + 0x1ECu));
    if (out_slot != nullptr) *out_slot = slot;
    if (slot < 0) return false;
    const std::uint32_t begin = rd32(player + 0x5Cu);
    const std::uint32_t end = rd32(player + 0x60u);
    if (!in_ram_word(begin) || end < begin) return false;
    const std::int32_t count = static_cast<std::int32_t>(end - begin) / 4;
    if (slot >= count) return false;
    const std::uint32_t entry_addr = begin + static_cast<std::uint32_t>(slot) * 4u;
    if (!in_ram_word(entry_addr)) return false;
    const std::uint32_t weapon = rd32(entry_addr);
    if (weapon == 0u || !in_ram_word(weapon + 0x68u)) return false;
    return rd32(weapon + 0x68u) == 0u;
}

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
    const std::uint32_t ctrl = ctx.gpr[4];
    const std::uint32_t msg = ctx.gpr[5];
    const std::uint32_t saved_ra = ctx.gpr[31];

    const bool is_tick = in_ram(ctrl) &&
                         rd32(ctrl + 4u) == kPlayerCtrlVtable &&
                         in_ram(msg) &&
                         rd32(msg) == rd32(kMsgDoTickIdAddr);
    const bool active = is_tick && live_gate();
    {
        static bool said_tick = false, said_active = false;
        if (is_tick && !said_tick) { said_tick = true; std::fprintf(stderr, "[controls] hook: first player tick seen\n"); }
        if (active && !said_active) { said_active = true; std::fprintf(stderr, "[controls] hook: first live-gameplay tick (twin-stick is driving)\n"); }
    }

    if (active) {
        g_tick_ms.store(fast_ms_u32(), std::memory_order_relaxed);
        const std::uint32_t seq = g_frame_seq.load(std::memory_order_relaxed);
        g_tick_frame.store(seq > 0u ? seq : 1u, std::memory_order_relaxed);
        g_tick_ever.store(true, std::memory_order_release);
    }

    call_guest_fast_or_dispatch(g_orig_ctrl, kPlayerCtrlHandleEvents);

    if (active) {
        const std::uint32_t player = rd32(ctrl + 0x258u);
        if (in_ram(player) && rd32(player + 0x14u) == kPlayerVtable) {
            g_active_weapon_full_auto.store(query_weapon_full_auto(ctrl, player), std::memory_order_relaxed);
            const std::uint32_t lock_state = rd32(ctrl + 0x1F4u);
            const std::uint32_t flip_state = rd32(ctrl + 0x120u);
            const bool unlocked = (lock_state == 0u || lock_state == 3u) && flip_state == 0u;
            g_last_unlocked.store(unlocked, std::memory_order_relaxed);
            g_unlocked_gameplay.store(unlocked, std::memory_order_release);
            const float dt = read_msg_dt(msg);

            const float lx = g_lx.load(std::memory_order_relaxed);
            const float ly = g_ly.load(std::memory_order_relaxed);
            const float rx = g_rx.load(std::memory_order_relaxed);

            if (unlocked) {
                g_drive_ms.store(fast_ms_u32(), std::memory_order_relaxed);
                const std::uint32_t seq = g_frame_seq.load(std::memory_order_relaxed);
                g_drive_frame.store(seq > 0u ? seq : 1u, std::memory_order_relaxed);
                g_drive_ever.store(true, std::memory_order_release);
                if (std::fabs(rx) < 0.40f) g_flick_armed = true;
                g_flick_cooldown = 0.0f;

                // 1. Right Stick X -> Smooth Yaw Turning
                const float rx_c = aim_curve(rx);
                const float sens_deg_s = aim_sens_deg_per_sec();
                const bool turning = std::fabs(rx_c) > 0.001f;

                if (turning && dt > 0.0f) {
                    const float delta_deg = -rx_c * sens_deg_s * dt;
                    const float orig_max_turn = rdf(player + 0x478u);
                    if (std::fabs(delta_deg) > orig_max_turn) {
                        wrf(player + 0x478u, std::fabs(delta_deg) + 1.0f);
                    }
                    const psprecomp::AllegrexContext saved = ctx;
                    ctx.gpr[4] = player;
                    ctx.fpr[12] = delta_deg;
                    call_guest_fast_or_dispatch(g_turn_fn, kTurnPlayerFn);
                    ctx = saved;
                    wrf(player + 0x478u, orig_max_turn);
                }

                // Keep camera yaw-lag tightening smoothly active while unlocked (tighter while turning, gentle decay on release).
                const std::uint32_t cam = g_last_cam.load(std::memory_order_relaxed);
                if (in_ram(cam) && rd32(cam + 4u) == kCamLookAtVtable) {
                    wrf(cam + 0xF8u, rdf(cam + 0xF8u) * (turning ? 0.25f : 0.60f));
                    wrf(cam + 0x108u, 0.0f);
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

                        const float boost_speed = rdf(ctrl + 0xCCu);
                        if (boost_speed > 0.0f) {
                            wrf(player + 0x34Cu, boost_speed);
                        } else {
                            wrf(player + 0x46Cu, -1.0f);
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
                } else if (g_flick_armed && abs_rx > 0.78f && g_flick_cooldown <= 0.0f) {
                    g_flick_armed = false;
                    g_flick_cooldown = 0.25f;
                    const psprecomp::AllegrexContext saved = ctx;
                    ctx.gpr[4] = ctrl;
                    call_guest_fast_or_dispatch(g_cycle_fn, kCycleTargetFn);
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
    const std::uint32_t cam = ctx.gpr[4];
    const std::uint32_t msg = ctx.gpr[5];
    const std::uint32_t saved_ra = ctx.gpr[31];

    // CCameraLookAtPoint::HandleEvents drives f_0880B5F0 (which reads +0x170/+0x174) on iMsgDoTick (rd32(0x08B2C560)).
    const bool is_cam_tick = in_ram(cam) &&
                             rd32(cam + 4u) == kCamLookAtVtable &&
                             in_ram(msg) &&
                             rd32(msg) == rd32(kMsgDoTickIdAddr);
    if (is_cam_tick) {
        g_last_cam.store(cam, std::memory_order_relaxed);
        static bool said_cam = false;
        if (!said_cam) {
            said_cam = true;
            std::fprintf(stderr, "[controls] cam hook: first tick cam=0x%08X min=%.1f max=%.1f pitch=%.1f\n",
                         cam, rdf(cam + 0x170u), rdf(cam + 0x174u), rdf(cam + 0x104u));
        }
    }

    const bool live = live_gate();
    if (!live) {
        g_pitch_idle_s = 0.0f;
    }

    if (is_cam_tick && live) {
        const std::uint32_t ctrl = rd32(kPlayerCtrlSingleton);
        const bool unlocked = (in_ram(ctrl) && rd32(ctrl + 4u) == kPlayerCtrlVtable)
                                  ? is_ctrl_unlocked(ctrl)
                                  : g_last_unlocked.load(std::memory_order_relaxed);

        const float orig_min = rdf(cam + 0x170u);
        const float orig_max = rdf(cam + 0x174u);
        const float min_bias = std::max(-kPitchBiasMaxDeg, std::min(0.0f, kPitchMinDeg - orig_min));
        const float max_bias = std::min(kPitchBiasMaxDeg, std::max(0.0f, kPitchMaxDeg - orig_max));

        float bias = std::clamp(g_pitch_bias_deg.load(std::memory_order_relaxed), min_bias, max_bias);
        if (unlocked) {
            const float dt = read_msg_dt(msg);
            const float rx = g_rx.load(std::memory_order_relaxed);
            const float ry = g_ry.load(std::memory_order_relaxed);
            const float y_thresh = std::max(0.22f, 0.35f * std::fabs(rx));
            const float abs_ry = std::fabs(ry);
            const float effective_ry = (abs_ry <= y_thresh)
                ? 0.0f
                : ((ry >= 0.0f ? 1.0f : -1.0f) * (abs_ry - y_thresh) / (1.0f - y_thresh));
            if (effective_ry != 0.0f) {
                g_pitch_idle_s = 0.0f;
                const float pitch_in = portablekit::port::invert_y() ? -effective_ry : effective_ry;
                const float ry_c = aim_curve(pitch_in);
                if (dt > 0.0f && std::fabs(ry_c) > 0.001f) {
                    const float pitch_deg_s = kPitchSensScale * aim_sens_deg_per_sec();
                    bias = std::clamp(bias + ry_c * pitch_deg_s * dt, min_bias, max_bias);
                    g_pitch_bias_deg.store(bias, std::memory_order_relaxed);
                }
            } else if (dt > 0.0f) {
                g_pitch_idle_s = std::min(1.0f, g_pitch_idle_s + dt);
                if (g_pitch_idle_s >= 0.60f && bias != 0.0f) {
                    const float step = 18.0f * dt;
                    if (std::fabs(bias) <= step) {
                        bias = 0.0f;
                    } else {
                        bias += (bias > 0.0f ? -step : step);
                    }
                    g_pitch_bias_deg.store(bias, std::memory_order_relaxed);
                }
            }
        }

        wrf(cam + 0x170u, orig_min + bias);
        wrf(cam + 0x174u, orig_max + bias);

        call_guest_fast_or_dispatch(g_orig_cam, kCameraHandleEvents);

        wrf(cam + 0x170u, orig_min);
        wrf(cam + 0x174u, orig_max);
    } else {
        call_guest_fast_or_dispatch(g_orig_cam, kCameraHandleEvents);
    }

    ctx.pc = saved_ra;
}

} // namespace

void install(psprecomp::Runtime &runtime) {
    g_orig_ctrl = nullptr;
    g_orig_cam = nullptr;
    g_turn_fn = nullptr;
    g_cycle_fn = nullptr;
    g_drive_ever.store(false, std::memory_order_relaxed);
    g_drive_ms.store(0u, std::memory_order_relaxed);
    g_frame_seq.store(1u, std::memory_order_relaxed);
    g_drive_frame.store(0u, std::memory_order_relaxed);
    g_tick_ever.store(false, std::memory_order_relaxed);
    g_tick_ms.store(0u, std::memory_order_relaxed);
    g_tick_frame.store(0u, std::memory_order_relaxed);
    g_live_gameplay.store(false, std::memory_order_release);
    g_unlocked_gameplay.store(false, std::memory_order_release);
    g_active_weapon_full_auto.store(false, std::memory_order_relaxed);
    g_pitch_bias_deg.store(0.0f, std::memory_order_relaxed);
    g_last_cam.store(0u, std::memory_order_relaxed);
    g_last_unlocked.store(false, std::memory_order_relaxed);
    g_flick_armed = true;
    g_flick_cooldown = 0.0f;
    g_pitch_idle_s = 0.0f;

    if (bot_or_script_active()) {
        std::fprintf(stderr, "[controls] twin-stick hooks NOT installed: bot/script active (the stick passes through to the game)\n");
        g_hooks_installed.store(false, std::memory_order_release);
        return;
    }

    auto &mem = runtime.memory();
    if (!mem.contains(kPlayerCtrlVtableSlot, 4u) || mem.load32(kPlayerCtrlVtableSlot) != kPlayerCtrlHandleEvents) {
        std::fprintf(stderr, "[controls] twin-stick hooks NOT installed: player controller vtable slot holds 0x%08X, expected 0x%08X\n",
                     mem.contains(kPlayerCtrlVtableSlot, 4u) ? mem.load32(kPlayerCtrlVtableSlot) : 0u, kPlayerCtrlHandleEvents);
        g_hooks_installed.store(false, std::memory_order_release);
        return;
    }

    if (psprecomp::exec_have_lean_table()) {
        g_orig_ctrl = psprecomp::exec_lean_entry(kPlayerCtrlHandleEvents);
        g_orig_cam = psprecomp::exec_lean_entry(kCameraHandleEvents);
        g_turn_fn = psprecomp::exec_lean_entry(kTurnPlayerFn);
        g_cycle_fn = psprecomp::exec_lean_entry(kCycleTargetFn);
    }

    // Patch only the vtable pointers to sentinel addresses outside g_lean_entry[] so g_lean_fast_ok stays 1.
    runtime.register_function(kPlayerCtrlHookAddr, &player_ctrl_wrapper, "infected_player_ctrl_handle_events");
    runtime.register_function(kCameraHookAddr, &camera_handle_events_wrapper, "infected_camera_handle_events");
    mem.store32(kPlayerCtrlVtableSlot, kPlayerCtrlHookAddr);
    int cam_patched = 0;
    for (std::uint32_t slot : kCameraVtableSlots) {
        if (mem.contains(slot, 4u) && mem.load32(slot) == kCameraHandleEvents) {
            mem.store32(slot, kCameraHookAddr);
            ++cam_patched;
        }
    }
    g_hooks_installed.store(true, std::memory_order_release);
    std::fprintf(stderr,
                 "[controls] twin-stick hooks installed (ctrl=%s cam=%s turn=%s cycle=%s cam_slots=%d)\n",
                 g_orig_ctrl != nullptr ? "lean" : "dispatch",
                 g_orig_cam != nullptr ? "lean" : "dispatch",
                 g_turn_fn != nullptr ? "lean" : "dispatch",
                 g_cycle_fn != nullptr ? "lean" : "dispatch",
                 cam_patched);
}

void frame(psprecomp::Runtime &) {
    g_frame_seq.fetch_add(1u, std::memory_order_relaxed);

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

    const bool modern = portablekit::port::control_layout() == portablekit::port::ControlLayout::Modern;
    bool unlocked = false;
    bool full_auto = false;
    std::int32_t weapon_slot = -1;
    if (live) {
        unlocked = is_ctrl_unlocked(ctrl);
        full_auto = query_weapon_full_auto(ctrl, player, &weapon_slot);
        g_last_unlocked.store(unlocked, std::memory_order_relaxed);
        g_active_weapon_full_auto.store(full_auto, std::memory_order_relaxed);
    } else {
        g_last_unlocked.store(false, std::memory_order_relaxed);
        g_active_weapon_full_auto.store(false, std::memory_order_relaxed);
        g_pitch_bias_deg.store(0.0f, std::memory_order_relaxed);
    }

    if (live) {
        static std::int32_t last_slot = -2;
        static int last_fa = -1;
        if (weapon_slot != last_slot || static_cast<int>(full_auto) != last_fa) {
            last_slot = weapon_slot;
            last_fa = full_auto ? 1 : 0;
            std::fprintf(stderr, "[controls] weapon: slot=%d mode=%s\n", weapon_slot, full_auto ? "full-auto" : "semi-auto");
        }
    }

    if (!live || !modern) {
        g_tick_ever.store(false, std::memory_order_relaxed);
        g_tick_ms.store(0u, std::memory_order_relaxed);
        g_tick_frame.store(0u, std::memory_order_relaxed);
        g_drive_ever.store(false, std::memory_order_relaxed);
        g_drive_ms.store(0u, std::memory_order_relaxed);
        g_drive_frame.store(0u, std::memory_order_relaxed);
    }

    if (!modern) {
        g_pitch_bias_deg.store(0.0f, std::memory_order_relaxed);
    }

    {
        static int last_live = -1, last_unlocked = -1;
        if (static_cast<int>(live) != last_live || static_cast<int>(unlocked) != last_unlocked) {
            last_live = live; last_unlocked = unlocked;
            std::fprintf(stderr, "[controls] gameplay state: live=%d unlocked=%d (world=%d paused_mode=%u ctrl_ok=%d player_ok=%d) hooks=%d\n", live ? 1 : 0, unlocked ? 1 : 0,
                         in_ram(world) ? 1 : 0, paused_mode, ctrl_ok ? 1 : 0, player_ok ? 1 : 0, g_hooks_installed.load() ? 1 : 0);
        }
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

bool hook_drive_fresh() noexcept {
    if (!g_drive_ever.load(std::memory_order_acquire)) {
        return false;
    }
    const std::uint32_t drive_frame_u32 = g_drive_frame.load(std::memory_order_relaxed);
    const std::uint32_t seq_u32 = g_frame_seq.load(std::memory_order_relaxed);
    if (drive_frame_u32 > 0u && (seq_u32 - drive_frame_u32) <= kFreshFrames) {
        return true;
    }
    const std::uint32_t drive_u32 = g_drive_ms.load(std::memory_order_relaxed);
    const std::uint32_t now_u32 = fast_ms_u32();
    return (now_u32 - drive_u32) < 250u;
}

bool hook_tick_fresh() noexcept {
    if (!g_tick_ever.load(std::memory_order_acquire)) {
        return false;
    }
    const std::uint32_t tick_frame_u32 = g_tick_frame.load(std::memory_order_relaxed);
    const std::uint32_t seq_u32 = g_frame_seq.load(std::memory_order_relaxed);
    if (tick_frame_u32 > 0u && (seq_u32 - tick_frame_u32) <= kFreshFrames) {
        return true;
    }
    const std::uint32_t tick_u32 = g_tick_ms.load(std::memory_order_relaxed);
    const std::uint32_t now_u32 = fast_ms_u32();
    return (now_u32 - tick_u32) < 250u;
}

bool hooks_installed() noexcept {
    return g_hooks_installed.load(std::memory_order_acquire);
}

bool is_active_weapon_full_auto() noexcept {
    return g_active_weapon_full_auto.load(std::memory_order_relaxed);
}

void set_live_input(float lx, float ly, float rx, float ry) noexcept {
    g_lx.store(lx, std::memory_order_relaxed);
    g_ly.store(ly, std::memory_order_relaxed);
    g_rx.store(rx, std::memory_order_relaxed);
    g_ry.store(ry, std::memory_order_relaxed);
}

} // namespace infected::controls
