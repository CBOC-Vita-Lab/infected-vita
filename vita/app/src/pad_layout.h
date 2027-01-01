// pad_layout.h - radial stick deadzone + Modern twin-stick shooter remapping (Vita handheld & PSTV/DS3/DS4).
// Header only and free of platform calls, so the app's pad reader (app_platform_hooks.cpp) and the host test
// (selftest/t_pad_layout_host.cpp) run the exact same code.
#pragma once

#include <cmath>
#include <cstdint>

namespace padlayout {

// PSP bit layout (matches plat::PadButton; repeated here so the header stands alone).
constexpr uint32_t kSelect   = 0x00000001u;
constexpr uint32_t kStart    = 0x00000008u;
constexpr uint32_t kLTrigger = 0x00000100u;
constexpr uint32_t kRTrigger = 0x00000200u;
constexpr uint32_t kTriangle = 0x00001000u;
constexpr uint32_t kCircle   = 0x00002000u;
constexpr uint32_t kCross    = 0x00004000u;
constexpr uint32_t kSquare   = 0x00008000u;
constexpr uint32_t kPspMask  = 0x0000FFFFu;

// Extended Vita / PSTV button bits above the 16-bit PSP range (matches plat::PadButton).
constexpr uint32_t kL2       = 0x00020000u;
constexpr uint32_t kR2       = 0x00040000u;
constexpr uint32_t kL3       = 0x00080000u;
constexpr uint32_t kR3       = 0x00100000u;

constexpr uint64_t kAutoFireHalfPeriodUs = 50000;   // 10 Hz semi-auto pulse (50 ms down, 50 ms up): clean down+up edges at 20-60 fps
constexpr uint64_t kSelectTapMaxUs       = 500000;  // SELECT pressed & released < 500 ms (without START) -> Map pulse
constexpr uint64_t kMapPulseUs           = 120000;  // 120 ms Map pulse so the 30 Hz game reliably samples it
constexpr uint8_t  kStickLow             = 40;      // fallback right stick y flick thresholds (when twin_stick_hooks == false)
constexpr uint8_t  kStickHigh            = 216;
constexpr uint64_t kRearLockNoTargetUs   = 150000;  // rear-touch Lock-On that finds no target is let go after this long

struct StickVec {
    float x = 0.0f;
    float y = 0.0f;
};

// Maps raw 0..255 stick axes (128 = center, x < 0 Left, y < 0 Up) into a circular radial deadzone with smooth rescaling.
inline StickVec radial_deadzone(uint8_t raw_x, uint8_t raw_y, uint8_t deadzone_pct) {
    float nx = (static_cast<float>(raw_x) - 128.0f) / 127.0f;
    float ny = (static_cast<float>(raw_y) - 128.0f) / 127.0f;
    if (nx < -1.0f) nx = -1.0f;
    if (ny < -1.0f) ny = -1.0f;

    float dz = static_cast<float>(deadzone_pct) * 0.01f;
    if (dz < 0.0f) dz = 0.0f;
    if (dz > 0.90f) dz = 0.90f;

    const float r = std::hypot(nx, ny);
    if (r <= dz || r <= 1e-6f) {
        return {0.0f, 0.0f};
    }
    float mag = (r - dz) / (1.0f - dz);
    if (mag > 1.0f) mag = 1.0f;
    const float scale = mag / r;
    return {nx * scale, ny * scale};
}

// Packs a normalized (-1..+1) stick axis back to PSP 0..255 (128 = center).
inline uint8_t pack_stick_u8(float v) {
    if (v <= -1.0f) return 0u;
    if (v >= 1.0f) return 255u;
    const float scaled = 128.0f + v * (v < 0.0f ? 128.0f : 127.0f);
    const int iv = static_cast<int>(scaled + (scaled >= 0.0f ? 0.5f : -0.5f));
    if (iv <= 0) return 0u;
    if (iv >= 255) return 255u;
    return static_cast<uint8_t>(iv);
}

struct Input {
    uint32_t buttons = 0;           // plat::PadButton bits (PSP bits + kL2/kR2/kL3/kR3)
    uint8_t right_y = 128;          // 0..255 (128 center); used only when !options.twin_stick_hooks
    bool has_ext_triggers = false;  // true on DS3/DS4 (L1/R1 distinct from L2/R2)
    bool rear_left = false;         // Vita handheld rear touchpad upper-left zone
    bool rear_right = false;        // Vita handheld rear touchpad upper-right zone
    bool lock_no_target = false;    // the game holds Lock-On and has no target (player controller lock state 2)
    bool right_stick_moved = false; // the right stick is clearly deflected (the player wants the camera)
};

struct Options {
    bool modern = true;             // ControlLayout::Modern
    bool in_gameplay = true;        // true during live gameplay; false in menus / pause / overlay
    bool auto_fire = true;          // hold-to-fire enabled
    bool native_auto_fire = false;  // true ONLY for full-auto weapons (MP5/Chainsaw) -> solid kCross; false for semi-auto -> 10 Hz pulse
    bool twin_stick_hooks = false;  // true when twin-stick camera hooks are active (do not map right_y -> Map)
    bool rear_touch = true;         // enable Vita rear touchpad Lock-On / Speed Boost
    bool swap_triggers = false;     // handheld: swap R/L (Primary/Viral); DS3/DS4: swap L1/R1 <-> L2/R2
};

struct State {
    bool fire_down = false;          // Primary fire trigger was down at the last read
    uint64_t fire_since_us = 0;      // When primary fire went down (semi-auto pulse phase)

    bool viral_down = false;         // Viral gun trigger was down at the last read
    uint64_t viral_since_us = 0;     // When viral gun trigger went down (10 Hz pulse phase)

    bool select_down = false;        // SELECT currently held in Modern gameplay
    bool select_saw_start = false;   // START was pressed while SELECT was held (settings menu combo)
    uint64_t select_since_us = 0;    // When SELECT went down
    uint64_t map_pulse_until_us = 0; // Active Map pulse end timestamp (0 = none)

    bool rear_no_target = false;       // rear-touch Lock-On is on with no target
    uint64_t rear_no_target_since_us = 0;
    bool rear_lock_dropped = false;    // let go until the finger lifts: a resting finger must not hold the camera

    void reset() {
        rear_no_target = false;
        rear_no_target_since_us = 0;
        rear_lock_dropped = false;
        fire_down = false;
        fire_since_us = 0;
        viral_down = false;
        viral_since_us = 0;
        select_down = false;
        select_saw_start = false;
        select_since_us = 0;
        map_pulse_until_us = 0;
    }
};

// Returns true if the player is holding Primary Fire (R/L in handheld Modern, R2/R1 on DS3/DS4, or Cross).
inline bool is_fire_held(const Input& in, const Options& opt) {
    if (in.buttons & kCross) return true;
    if (!opt.modern || !opt.in_gameplay) return false;
    if (in.has_ext_triggers) {
        return opt.swap_triggers ? ((in.buttons & kRTrigger) != 0u) : ((in.buttons & kR2) != 0u);
    }
    return opt.swap_triggers ? ((in.buttons & kLTrigger) != 0u) : ((in.buttons & kRTrigger) != 0u);
}

inline uint32_t apply(State& st, const Input& in, const Options& opt, uint64_t now_us) {
    if (!opt.modern || !opt.in_gameplay) {
        st.reset();
        uint32_t out = in.buttons;
        if (in.has_ext_triggers) {
            if (out & kL2) out |= kLTrigger;
            if (out & kR2) out |= kRTrigger;
        }
        return out & kPspMask;
    }

    uint32_t out = (in.buttons & kPspMask) & ~(kLTrigger | kRTrigger);

    // Track short SELECT tap (< 500 ms, without START) -> 120 ms Map (PSP L) pulse.
    if (in.buttons & kSelect) {
        if (!st.select_down) {
            st.select_down = true;
            st.select_since_us = now_us;
            st.select_saw_start = (in.buttons & kStart) != 0u;
        } else if (in.buttons & kStart) {
            st.select_saw_start = true;
        }
    } else if (st.select_down) {
        const uint64_t held = now_us >= st.select_since_us ? now_us - st.select_since_us : 0;
        if (!st.select_saw_start && held < kSelectTapMaxUs) {
            st.map_pulse_until_us = now_us + kMapPulseUs;
        }
        st.select_down = false;
        st.select_saw_start = false;
    }

    // START+SELECT with L+R (or L2+R2) is the quit chord. Keep one shoulder visible: the settings menu's chord guard
    // looks for it, and it must not open over the game while the quit is held. Nothing fires.
    constexpr uint32_t kChordFace = kSelect | kStart, kShoulders = kLTrigger | kRTrigger, kTriggers = kL2 | kR2;
    if ((in.buttons & kChordFace) == kChordFace &&
        ((in.buttons & kShoulders) == kShoulders || (in.has_ext_triggers && (in.buttons & kTriggers) == kTriggers))) {
        st.fire_down = false;
        st.viral_down = false;
        return out | kRTrigger;
    }

    bool map_trigger = false;
    if (st.map_pulse_until_us != 0) {
        if (now_us < st.map_pulse_until_us) {
            map_trigger = true;
        } else {
            st.map_pulse_until_us = 0;
        }
    }

    bool fire_trigger = false;
    bool lock_trigger = false;
    bool viral_trigger = false;
    bool boost_trigger = false;

    // Rear-touch Lock-On is a hold on a pad the fingers rest on. While it finds no target the game ignores the right stick,
    // so it is let go (after 150 ms, or at once when the right stick is used) until the finger lifts and touches again.
    const bool rear_lock = !in.has_ext_triggers && opt.rear_touch && in.rear_right;
    if (!rear_lock) {
        st.rear_lock_dropped = false;
        st.rear_no_target = false;
    } else if (!in.lock_no_target) {
        st.rear_no_target = false;
    } else if (!st.rear_lock_dropped) {
        if (!st.rear_no_target) {
            st.rear_no_target = true;
            st.rear_no_target_since_us = now_us;
        }
        if (in.right_stick_moved ||
            (now_us >= st.rear_no_target_since_us && now_us - st.rear_no_target_since_us >= kRearLockNoTargetUs)) {
            st.rear_lock_dropped = true;
        }
    }

    if (in.has_ext_triggers) {
        if (!opt.swap_triggers) {
            fire_trigger  = (in.buttons & kR2) != 0u;
            viral_trigger = (in.buttons & kL2) != 0u;
            lock_trigger  = (in.buttons & kRTrigger) != 0u;
            boost_trigger = ((in.buttons & kLTrigger) != 0u) || ((in.buttons & kL3) != 0u);
        } else {
            fire_trigger  = (in.buttons & kRTrigger) != 0u;
            viral_trigger = (in.buttons & kLTrigger) != 0u;
            lock_trigger  = (in.buttons & kR2) != 0u;
            boost_trigger = ((in.buttons & kL2) != 0u) || ((in.buttons & kL3) != 0u);
        }
        if (in.buttons & kR3) map_trigger = true;
    } else {
        if (!opt.swap_triggers) {
            fire_trigger  = (in.buttons & kRTrigger) != 0u;
            viral_trigger = (in.buttons & kLTrigger) != 0u;
        } else {
            fire_trigger  = (in.buttons & kLTrigger) != 0u;
            viral_trigger = (in.buttons & kRTrigger) != 0u;
        }
        lock_trigger  = rear_lock && !st.rear_lock_dropped;
        boost_trigger = opt.rear_touch && in.rear_left;
        if (!opt.twin_stick_hooks && (in.right_y <= kStickLow || in.right_y >= kStickHigh)) {
            map_trigger = true;
        }
    }

    if (lock_trigger)  out |= kRTrigger;
    if (boost_trigger) out |= kCircle;
    if (map_trigger)   out |= kLTrigger;

    if (viral_trigger) {
        if (!st.viral_down) {
            st.viral_down = true;
            st.viral_since_us = now_us;
        }
        if (!opt.auto_fire) {
            out |= kSquare;
        } else {
            const uint64_t held = now_us >= st.viral_since_us ? now_us - st.viral_since_us : 0;
            if (((held / kAutoFireHalfPeriodUs) & 1u) == 0u) out |= kSquare;
        }
    } else {
        st.viral_down = false;
    }

    if (fire_trigger) {
        if (!st.fire_down) {
            st.fire_down = true;
            st.fire_since_us = now_us;
        }
        if (!opt.auto_fire || opt.native_auto_fire) {
            out |= kCross;
        } else {
            const uint64_t held = now_us >= st.fire_since_us ? now_us - st.fire_since_us : 0;
            if (((held / kAutoFireHalfPeriodUs) & 1u) == 0u) out |= kCross;
        }
    } else {
        st.fire_down = false;
    }

    return out;
}

// Legacy 6-argument overload (defaults to handheld gameplay without engine twin-stick/native-autofire hooks).
inline uint32_t apply(State& st, bool modern, bool auto_fire, uint32_t raw, uint8_t right_y, uint64_t now_us) {
    Input in;
    in.buttons = raw;
    in.right_y = right_y;
    Options opt;
    opt.modern = modern;
    opt.in_gameplay = true;
    opt.auto_fire = auto_fire;
    opt.native_auto_fire = false;
    opt.twin_stick_hooks = false;
    opt.rear_touch = false;
    opt.swap_triggers = false;
    return apply(st, in, opt, now_us);
}

}  // namespace padlayout
