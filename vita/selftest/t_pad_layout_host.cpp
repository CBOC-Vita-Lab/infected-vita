// Host test of the radial deadzone + Modern twin-stick layout (app/src/pad_layout.h). Build and run on any machine:
//   clang++ -O2 -std=c++17 -Wall -Wextra -Ivita/app/src vita/selftest/t_pad_layout_host.cpp -o /tmp/t_pad_layout_host && /tmp/t_pad_layout_host
#include "pad_layout.h"

#include <cmath>
#include <stdio.h>

using namespace padlayout;

static int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

static const uint32_t kUp = 0x10u;

static bool nearf(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

int main() {
    // 1. Classic & Menus passthrough.
    {
        State st;
        Input in;
        Options opt;
        opt.modern = false;
        opt.in_gameplay = true;
        in.buttons = kLTrigger | kRTrigger | kCross;
        in.right_y = 0;
        CHECK(apply(st, in, opt, 1000) == (kLTrigger | kRTrigger | kCross));

        // PSTV in Classic / Menus: L2/R2 OR into LTrigger/RTrigger, extended bits dropped.
        in.has_ext_triggers = true;
        in.buttons = kL2 | kR2 | kL3 | kR3 | kStart;
        CHECK(apply(st, in, opt, 2000) == (kLTrigger | kRTrigger | kStart));

        // Modern in menus (in_gameplay = false): passthrough + state reset (no trigger/rear-touch remapping).
        opt.modern = true;
        opt.in_gameplay = false;
        in.has_ext_triggers = false;
        in.buttons = kLTrigger | kRTrigger | kSelect;
        in.rear_left = true;
        in.rear_right = true;
        CHECK(apply(st, in, opt, 3000) == (kLTrigger | kRTrigger | kSelect));
        // Menu passthrough does NOT treat R1 or R2 as Modern fire, only Cross.
        in.buttons = kRTrigger;
        CHECK(!is_fire_held(in, opt));
        in.buttons = kCross;
        CHECK(is_fire_held(in, opt));
        in.has_ext_triggers = true;
        in.buttons = kR2;
        CHECK(!is_fire_held(in, opt));
        in.has_ext_triggers = false;
        opt.modern = false;
        in.buttons = kRTrigger;
        CHECK(!is_fire_held(in, opt));
        in.buttons = kCross;
        CHECK(is_fire_held(in, opt));
    }

    // 2. Modern live gameplay on handheld Vita (Two-Gun Shoulders + swap_triggers + Rear Touch).
    {
        State st;
        Options opt;
        opt.modern = true;
        opt.in_gameplay = true;
        opt.auto_fire = true;
        opt.native_auto_fire = true;
        opt.twin_stick_hooks = true;
        opt.rear_touch = true;

        Input in;
        // Idle.
        CHECK(apply(st, in, opt, 10000) == 0);

        // Kept buttons.
        const uint32_t keep = kCross | kSquare | kCircle | kTriangle | kUp | kStart;
        in.buttons = keep;
        CHECK(apply(st, in, opt, 11000) == keep);

        // Default (!swap_triggers): R -> Primary Gun (kCross); L -> Viral Gun (kSquare).
        in.buttons = kLTrigger;
        CHECK(apply(st, in, opt, 12000) == kSquare);
        CHECK(!is_fire_held(in, opt));
        in.buttons = kRTrigger;
        CHECK(apply(st, in, opt, 13000) == kCross);
        CHECK(is_fire_held(in, opt));
        in.buttons = kCross;
        CHECK(is_fire_held(in, opt));
        in.buttons = kR2;
        CHECK(!is_fire_held(in, opt));

        // Handheld swap_triggers ON: L -> Primary Gun (kCross); R -> Viral Gun (kSquare).
        opt.swap_triggers = true;
        in.buttons = 0;
        CHECK(apply(st, in, opt, 13200) == 0);
        in.buttons = kLTrigger;
        CHECK(apply(st, in, opt, 13400) == kCross);
        CHECK(is_fire_held(in, opt));
        in.buttons = kRTrigger;
        CHECK(apply(st, in, opt, 13600) == kSquare);
        CHECK(!is_fire_held(in, opt));
        in.buttons = kCross;
        CHECK(is_fire_held(in, opt));
        opt.swap_triggers = false;

        // Twin-stick hooks active: right_y extremes do NOT open Map.
        in.buttons = 0;
        in.right_y = 0;
        CHECK(apply(st, in, opt, 14000) == 0);
        in.right_y = 255;
        CHECK(apply(st, in, opt, 15000) == 0);

        // Fallback when twin_stick_hooks == false: right_y flick opens Map.
        opt.twin_stick_hooks = false;
        in.right_y = 40;
        CHECK(apply(st, in, opt, 16000) == kLTrigger);
        in.right_y = 41;
        CHECK(apply(st, in, opt, 16500) == 0);
        in.right_y = 216;
        CHECK(apply(st, in, opt, 17000) == kLTrigger);
        opt.twin_stick_hooks = true;
        in.right_y = 128;

        // Rear touchpad: rear_right -> Lock-On & Strafe (kRTrigger), rear_left -> Speed Boost (kCircle).
        in.rear_right = true;
        CHECK(apply(st, in, opt, 18000) == kRTrigger);
        in.rear_right = false;
        in.rear_left = true;
        CHECK(apply(st, in, opt, 19000) == kCircle);
        in.rear_left = true;
        in.rear_right = true;
        CHECK(apply(st, in, opt, 20000) == (kRTrigger | kCircle));

        // Rear touch disabled in settings -> ignored.
        opt.rear_touch = false;
        CHECK(apply(st, in, opt, 21000) == 0);
        opt.rear_touch = true;
        in.rear_left = false;
        in.rear_right = false;
    }

    // 3. SELECT short tap -> 120 ms Map pulse; SELECT+START or long hold -> NO Map pulse.
    {
        State st;
        Options opt;
        opt.modern = true;
        opt.in_gameplay = true;
        opt.twin_stick_hooks = true;
        Input in;

        // Short tap (100 ms): emits 120 ms kLTrigger pulse after release.
        in.buttons = kSelect;
        CHECK(apply(st, in, opt, 100000) == kSelect);
        CHECK(apply(st, in, opt, 180000) == kSelect);
        in.buttons = 0;
        CHECK(apply(st, in, opt, 200000) == kLTrigger);
        CHECK(apply(st, in, opt, 319999) == kLTrigger);
        CHECK(apply(st, in, opt, 320000) == 0);

        // Forgiving tap (400 ms < 500 ms): still emits 120 ms kLTrigger pulse after release.
        in.buttons = kSelect;
        CHECK(apply(st, in, opt, 400000) == kSelect);
        in.buttons = 0;
        CHECK(apply(st, in, opt, 800000) == kLTrigger);
        CHECK(apply(st, in, opt, 919999) == kLTrigger);
        CHECK(apply(st, in, opt, 920000) == 0);

        // Long hold (550 ms >= 500 ms): NO Map pulse on release.
        in.buttons = kSelect;
        CHECK(apply(st, in, opt, 1000000) == kSelect);
        in.buttons = 0;
        CHECK(apply(st, in, opt, 1550000) == 0);

        // SELECT + START combo (START pressed while SELECT held): NO Map pulse!
        in.buttons = kSelect;
        CHECK(apply(st, in, opt, 1600000) == kSelect);
        in.buttons = kSelect | kStart;
        CHECK(apply(st, in, opt, 1650000) == (kSelect | kStart));
        in.buttons = kStart;
        CHECK(apply(st, in, opt, 1700000) == kStart);
        in.buttons = 0;
        CHECK(apply(st, in, opt, 1750000) == 0);

        // START + SELECT combo (START pressed before SELECT): NO Map pulse!
        in.buttons = kStart | kSelect;
        CHECK(apply(st, in, opt, 1800000) == (kStart | kSelect));
        in.buttons = 0;
        CHECK(apply(st, in, opt, 1850000) == 0);

        // Opening overlay menu during SELECT hold or active Map pulse resets state (no Map pulse on resume).
        in.buttons = kSelect;
        CHECK(apply(st, in, opt, 1900000) == kSelect);
        opt.in_gameplay = false;
        CHECK(apply(st, in, opt, 1950000) == kSelect);
        opt.in_gameplay = true;
        in.buttons = 0;
        CHECK(apply(st, in, opt, 2000000) == 0);

        in.buttons = kSelect;
        CHECK(apply(st, in, opt, 2100000) == kSelect);
        in.buttons = 0;
        CHECK(apply(st, in, opt, 2150000) == kLTrigger);
        opt.in_gameplay = false;
        CHECK(apply(st, in, opt, 2160000) == 0);
        opt.in_gameplay = true;
        CHECK(apply(st, in, opt, 2170000) == 0);
    }

    // 4. PSTV / DS3 / DS4 triggers + swap_triggers.
    {
        State st;
        Options opt;
        opt.modern = true;
        opt.in_gameplay = true;
        opt.native_auto_fire = true;
        opt.twin_stick_hooks = true;

        Input in;
        in.has_ext_triggers = true;

        // Default (!swap_triggers): R2 Primary Fire, L2 Viral Gun, R1 Lock-on, L1/L3 Boost, R3 Map.
        in.buttons = kR2;
        CHECK(apply(st, in, opt, 10000) == kCross);
        CHECK(is_fire_held(in, opt));
        in.buttons = kL2;
        CHECK(apply(st, in, opt, 11000) == kSquare);
        CHECK(!is_fire_held(in, opt));
        in.buttons = kRTrigger;
        CHECK(apply(st, in, opt, 12000) == kRTrigger);
        CHECK(!is_fire_held(in, opt));
        in.buttons = kLTrigger;
        CHECK(apply(st, in, opt, 13000) == kCircle);
        in.buttons = kL3;
        CHECK(apply(st, in, opt, 14000) == kCircle);
        in.buttons = kR3;
        CHECK(apply(st, in, opt, 15000) == kLTrigger);

        // Swapped (swap_triggers = true): R1 Primary Fire, L1 Viral Gun, R2 Lock-on, L2/L3 Boost, R3 Map.
        opt.swap_triggers = true;
        in.buttons = kRTrigger;
        CHECK(apply(st, in, opt, 20000) == kCross);
        CHECK(is_fire_held(in, opt));
        in.buttons = kLTrigger;
        CHECK(apply(st, in, opt, 21000) == kSquare);
        CHECK(!is_fire_held(in, opt));
        in.buttons = kR2;
        CHECK(apply(st, in, opt, 22000) == kRTrigger);
        CHECK(!is_fire_held(in, opt));
        in.buttons = kL2;
        CHECK(apply(st, in, opt, 23000) == kCircle);
        in.buttons = kL3;
        CHECK(apply(st, in, opt, 24000) == kCircle);
        in.buttons = kR3;
        CHECK(apply(st, in, opt, 25000) == kLTrigger);
        in.buttons = kCross;
        CHECK(is_fire_held(in, opt));
        opt.swap_triggers = false;
        in.buttons = kCross;
        CHECK(is_fire_held(in, opt));
    }

    // 5. Radial deadzone rescaling & cardinal independence.
    {
        // Center -> zero.
        StickVec c = radial_deadzone(128, 128, 10);
        CHECK(nearf(c.x, 0.0f) && nearf(c.y, 0.0f));
        CHECK(pack_stick_u8(c.x) == 128 && pack_stick_u8(c.y) == 128);

        // Inside 10% deadzone (12/127 = 0.0945 <= 0.10) -> zero.
        StickVec inside = radial_deadzone(140, 128, 10);
        CHECK(nearf(inside.x, 0.0f) && nearf(inside.y, 0.0f));

        // Circular boundary: at 15% dz, (0.10, 0.10) has r=0.1414 <= 0.15 (zero),
        // while (0.12, 0.12) has r=0.1697 > 0.15 (non-zero, smooth!).
        StickVec diag_in = radial_deadzone(141, 141, 15);   // 13/127 = 0.10236 -> r=0.1448 <= 0.15
        CHECK(nearf(diag_in.x, 0.0f) && nearf(diag_in.y, 0.0f));
        StickVec diag_out = radial_deadzone(144, 144, 15);  // 16/127 = 0.12598 -> r=0.1782 > 0.15
        CHECK(diag_out.x > 0.0f && diag_out.y > 0.0f && nearf(diag_out.x, diag_out.y));
        CHECK(std::hypot(diag_out.x, diag_out.y) < 0.05f);  // smooth ramp from zero!

        // Cardinal independence & full extremes.
        StickVec right = radial_deadzone(255, 128, 15);
        CHECK(nearf(right.x, 1.0f) && right.y == 0.0f);
        CHECK(pack_stick_u8(right.x) == 255);

        StickVec up = radial_deadzone(128, 0, 15);
        CHECK(up.x == 0.0f && nearf(up.y, -1.0f));
        CHECK(pack_stick_u8(up.y) == 0);

        // Full corners clamped to unit circle.
        StickVec corner = radial_deadzone(255, 255, 10);
        CHECK(nearf(std::hypot(corner.x, corner.y), 1.0f));
        CHECK(nearf(corner.x, 0.707107f) && nearf(corner.y, 0.707107f));
        StickVec neg_corner = radial_deadzone(0, 0, 10);
        CHECK(nearf(std::hypot(neg_corner.x, neg_corner.y), 1.0f));
        CHECK(nearf(neg_corner.x, -0.707107f) && nearf(neg_corner.y, -0.707107f));

        // 0% deadzone: center stays 0, tiny 1-unit deflection passes through smoothly.
        StickVec dz0_center = radial_deadzone(128, 128, 0);
        CHECK(nearf(dz0_center.x, 0.0f) && nearf(dz0_center.y, 0.0f));
        StickVec dz0_step = radial_deadzone(129, 128, 0);
        CHECK(dz0_step.x > 0.0f && nearf(dz0_step.x, 1.0f / 127.0f) && dz0_step.y == 0.0f);

        // 20% deadzone: 25/127 = 0.19685 <= 0.20 -> zero; 26/127 = 0.20472 > 0.20 -> positive.
        StickVec dz20_in = radial_deadzone(153, 128, 20);
        CHECK(nearf(dz20_in.x, 0.0f) && nearf(dz20_in.y, 0.0f));
        StickVec dz20_out = radial_deadzone(154, 128, 20);
        CHECK(dz20_out.x > 0.0f && dz20_out.x < 0.02f && dz20_out.y == 0.0f);

        // Negative extreme raw=0 clamps cleanly to -1.0f and packs to 0.
        StickVec left_max = radial_deadzone(0, 128, 20);
        CHECK(nearf(left_max.x, -1.0f) && left_max.y == 0.0f);
        CHECK(pack_stick_u8(left_max.x) == 0);
        CHECK(pack_stick_u8(-1.5f) == 0 && pack_stick_u8(1.5f) == 255);
    }

    // 6. Full-auto solid kCross vs semi-auto 10 Hz pulse (30 fps & 60 fps edge-safe) + direct Cross passthrough.
    {
        Input in;
        in.buttons = kRTrigger;

        // Full-auto weapon (native_auto_fire == true): solid kCross (zero gaps!).
        State nat;
        Options nopt;
        nopt.modern = true;
        nopt.in_gameplay = true;
        nopt.auto_fire = true;
        nopt.native_auto_fire = true;
        for (uint64_t t = 100000; t < 500000; t += 5000) {
            CHECK((apply(nat, in, nopt, t) & kCross) != 0);
        }

        // Semi-auto weapon (native_auto_fire == false): 10 Hz (50000 us half-period -> 10 down+up cycles in 1 second).
        State fb;
        Options fopt;
        fopt.modern = true;
        fopt.in_gameplay = true;
        fopt.auto_fire = true;
        fopt.native_auto_fire = false;
        const uint64_t t0 = 1000000;
        int edges = 0;
        bool last = false;
        CHECK(apply(fb, in, fopt, t0) == kCross);
        for (uint64_t t = t0; t < t0 + 1000000; t += 1000) {
            const uint32_t out = apply(fb, in, fopt, t);
            const bool down = (out & kCross) != 0;
            if (down && !last) edges++;
            last = down;
            CHECK((out & kRTrigger) == 0);
        }
        CHECK(edges == 10);

        // Verify clean down+up edges (required by f_088A0904 + f_088A0BDC!) at BOTH 30 fps and 60 fps ticks!
        const uint64_t kFrameDts[2] = {16667ull, 33333ull};
        for (int fi = 0; fi < 2; ++fi) {
            const uint64_t dt = kFrameDts[fi];
            State st_fps;
            int rises = 0, falls = 0;
            bool prev = false;
            for (uint64_t t = t0; t < t0 + 1000000; t += dt) {
                const bool down = (apply(st_fps, in, fopt, t) & kCross) != 0;
                if (down && !prev) rises++;
                if (!down && prev) falls++;
                prev = down;
            }
            CHECK(rises >= 9 && rises <= 11);
            CHECK(falls >= 9 && falls <= 11);
        }

        // Quick single tap of R (< 50 ms) emits HIGH then immediately LOW on release so release-fire shoots instantaneously.
        State tap;
        in.buttons = kRTrigger;
        CHECK(apply(tap, in, fopt, t0) == kCross);
        CHECK(apply(tap, in, fopt, t0 + 20000) == kCross);
        in.buttons = 0;
        CHECK(apply(tap, in, fopt, t0 + 30000) == 0);

        // Releasing resets phase; next press fires immediately.
        in.buttons = 0;
        CHECK(apply(fb, in, fopt, t0 + 1234567) == 0);
        in.buttons = kRTrigger;
        CHECK(apply(fb, in, fopt, t0 + 1234567 + 15000) == kCross);

        // Direct Cross button passes straight through unmodified (never pulsed, never dropped).
        State direct;
        in.buttons = kCross;
        for (uint64_t t = t0; t < t0 + 250000; t += 10000) {
            CHECK(apply(direct, in, fopt, t) == kCross);
        }
        in.buttons = 0;
        CHECK(apply(direct, in, fopt, t0 + 260000) == 0);

        // Hold-to-fire OFF: holding R holds solid kCross (no pulsing).
        State noaf;
        Options noaf_opt = fopt;
        noaf_opt.auto_fire = false;
        in.buttons = kRTrigger;
        for (uint64_t t = t0; t < t0 + 250000; t += 10000) {
            CHECK(apply(noaf, in, noaf_opt, t) == kCross);
        }

        // Legacy 6-arg overload still works cleanly (L -> Viral Gun kSquare, right_y=0 -> Map kLTrigger).
        State leg;
        CHECK(apply(leg, true, true, kLTrigger, 0, 1000) == (kSquare | kLTrigger));
        CHECK(apply(leg, false, true, kLTrigger | kRTrigger, 0, 2000) == (kLTrigger | kRTrigger));
    }

    // 7. Viral Gun 10 Hz pulsing (30 fps & 60 fps edge-safe, quick tap, direct Square passthrough, auto_fire OFF).
    {
        const uint64_t t0 = 2000000;
        Options vopt;
        vopt.modern = true;
        vopt.in_gameplay = true;
        vopt.auto_fire = true;
        // Even when primary weapon is full-auto, Viral Gun trigger still pulses kSquare at 10 Hz.
        vopt.native_auto_fire = true;

        Input in;
        in.buttons = kLTrigger;

        // 10 Hz (50000 us half-period -> 10 down+up cycles in 1 second).
        State vst;
        int edges = 0;
        bool last = false;
        CHECK(apply(vst, in, vopt, t0) == kSquare);
        for (uint64_t t = t0; t < t0 + 1000000; t += 1000) {
            const uint32_t out = apply(vst, in, vopt, t);
            const bool down = (out & kSquare) != 0;
            if (down && !last) edges++;
            last = down;
            CHECK((out & kLTrigger) == 0);
        }
        CHECK(edges == 10);

        // Verify clean down+up edges at BOTH 30 fps and 60 fps ticks!
        const uint64_t kFrameDts[2] = {16667ull, 33333ull};
        for (int fi = 0; fi < 2; ++fi) {
            const uint64_t dt = kFrameDts[fi];
            State st_fps;
            int rises = 0, falls = 0;
            bool prev = false;
            for (uint64_t t = t0; t < t0 + 1000000; t += dt) {
                const bool down = (apply(st_fps, in, vopt, t) & kSquare) != 0;
                if (down && !prev) rises++;
                if (!down && prev) falls++;
                prev = down;
            }
            CHECK(rises >= 9 && rises <= 11);
            CHECK(falls >= 9 && falls <= 11);
        }

        // Quick single tap of L (< 50 ms) emits HIGH then immediately LOW on release.
        State vtap;
        in.buttons = kLTrigger;
        CHECK(apply(vtap, in, vopt, t0) == kSquare);
        CHECK(apply(vtap, in, vopt, t0 + 20000) == kSquare);
        in.buttons = 0;
        CHECK(apply(vtap, in, vopt, t0 + 30000) == 0);

        // Releasing resets phase; next press fires immediately.
        in.buttons = 0;
        CHECK(apply(vst, in, vopt, t0 + 1234567) == 0);
        in.buttons = kLTrigger;
        CHECK(apply(vst, in, vopt, t0 + 1234567 + 15000) == kSquare);

        // Direct Square face button passes straight through unmodified (never pulsed, never dropped).
        State direct_sq;
        in.buttons = kSquare;
        for (uint64_t t = t0; t < t0 + 250000; t += 10000) {
            CHECK(apply(direct_sq, in, vopt, t) == kSquare);
        }
        in.buttons = 0;
        CHECK(apply(direct_sq, in, vopt, t0 + 260000) == 0);

        // Hold-to-fire OFF: holding L holds solid kSquare (no pulsing).
        State vnoaf;
        Options vnoaf_opt = vopt;
        vnoaf_opt.auto_fire = false;
        in.buttons = kLTrigger;
        for (uint64_t t = t0; t < t0 + 250000; t += 10000) {
            CHECK(apply(vnoaf, in, vnoaf_opt, t) == kSquare);
        }
    }

    // 8. Simultaneous Primary + Viral held together with staggered press/release (handheld L+R & PSTV L2+R2).
    for (int mode = 0; mode < 2; ++mode) {
        const bool pstv = (mode == 1);
        const uint32_t btn_primary = pstv ? kR2 : kRTrigger;
        const uint32_t btn_viral   = pstv ? kL2 : kLTrigger;
        const uint64_t t0 = 3000000;

        // (a) Semi-auto primary + viral pulsing: independent staggered phases, clean release.
        {
            State st;
            Options opt;
            opt.modern = true;
            opt.in_gameplay = true;
            opt.auto_fire = true;
            opt.native_auto_fire = false;
            opt.twin_stick_hooks = true;

            Input in;
            in.has_ext_triggers = pstv;

            // Press primary at t0 -> HIGH.
            in.buttons = btn_primary;
            CHECK(apply(st, in, opt, t0) == kCross);
            // Add viral at t0+25ms -> both HIGH.
            in.buttons = btn_primary | btn_viral;
            CHECK(apply(st, in, opt, t0 + 25000) == (kCross | kSquare));
            // At t0+55ms -> primary LOW (55ms), viral HIGH (30ms).
            CHECK(apply(st, in, opt, t0 + 55000) == kSquare);
            // At t0+80ms -> primary LOW (80ms), viral LOW (55ms).
            CHECK(apply(st, in, opt, t0 + 80000) == 0);
            // At t0+105ms -> primary HIGH (105ms), viral LOW (80ms).
            CHECK(apply(st, in, opt, t0 + 105000) == kCross);
            // At t0+130ms -> both HIGH (130ms / 105ms).
            CHECK(apply(st, in, opt, t0 + 130000) == (kCross | kSquare));
            // Release primary at t0+140ms while keeping viral held -> viral continues undisturbed.
            in.buttons = btn_viral;
            CHECK(apply(st, in, opt, t0 + 140000) == kSquare);  // viral held 115ms (HIGH)
            CHECK(apply(st, in, opt, t0 + 180000) == 0);        // viral held 155ms (LOW)
            CHECK(apply(st, in, opt, t0 + 230000) == kSquare);  // viral held 205ms (HIGH)
            // Release viral -> idle.
            in.buttons = 0;
            CHECK(apply(st, in, opt, t0 + 240000) == 0);
        }

        // (b) Full-auto primary + viral pulsing: solid kCross while kSquare pulses independently.
        {
            State st;
            Options opt;
            opt.modern = true;
            opt.in_gameplay = true;
            opt.auto_fire = true;
            opt.native_auto_fire = true;
            opt.twin_stick_hooks = true;

            Input in;
            in.has_ext_triggers = pstv;

            // Press viral first at t0 -> HIGH.
            in.buttons = btn_viral;
            CHECK(apply(st, in, opt, t0) == kSquare);
            // Add primary at t0+25ms -> both HIGH.
            in.buttons = btn_primary | btn_viral;
            CHECK(apply(st, in, opt, t0 + 25000) == (kCross | kSquare));
            // At t0+55ms -> viral LOW (55ms), primary stays solid HIGH.
            CHECK(apply(st, in, opt, t0 + 55000) == kCross);
            // At t0+105ms -> viral HIGH (105ms), primary stays solid HIGH.
            CHECK(apply(st, in, opt, t0 + 105000) == (kCross | kSquare));
            // Release viral at t0+120ms while keeping primary held -> solid kCross.
            in.buttons = btn_primary;
            CHECK(apply(st, in, opt, t0 + 120000) == kCross);
            CHECK(apply(st, in, opt, t0 + 180000) == kCross);
            // Release primary -> idle.
            in.buttons = 0;
            CHECK(apply(st, in, opt, t0 + 200000) == 0);
        }
    }

    // 9. swap_triggers = true with auto_fire = true (semi-auto) and auto_fire = false (handheld & PSTV).
    for (int mode = 0; mode < 2; ++mode) {
        const bool pstv = (mode == 1);
        const uint32_t btn_primary = pstv ? kRTrigger : kLTrigger;
        const uint32_t btn_viral   = pstv ? kLTrigger : kRTrigger;
        const uint64_t t0 = 4000000;

        // (a) swap_triggers = true, auto_fire = true, semi-auto (native_auto_fire = false).
        {
            State st;
            Options opt;
            opt.modern = true;
            opt.in_gameplay = true;
            opt.auto_fire = true;
            opt.native_auto_fire = false;
            opt.twin_stick_hooks = true;
            opt.swap_triggers = true;

            Input in;
            in.has_ext_triggers = pstv;

            // Primary trigger pulses kCross at 10 Hz.
            in.buttons = btn_primary;
            CHECK(is_fire_held(in, opt));
            CHECK(apply(st, in, opt, t0) == kCross);
            CHECK(apply(st, in, opt, t0 + 55000) == 0);
            CHECK(apply(st, in, opt, t0 + 105000) == kCross);

            // Release primary, press viral trigger -> pulses kSquare at 10 Hz.
            in.buttons = btn_viral;
            CHECK(!is_fire_held(in, opt));
            CHECK(apply(st, in, opt, t0 + 200000) == kSquare);
            CHECK(apply(st, in, opt, t0 + 255000) == 0);
            CHECK(apply(st, in, opt, t0 + 305000) == kSquare);

            // On PSTV, swapped R2/L2 stay solid Lock-On / Boost (never pulsed).
            if (pstv) {
                in.buttons = kR2 | kL2;
                CHECK(!is_fire_held(in, opt));
                for (uint64_t t = t0 + 400000; t < t0 + 600000; t += 25000) {
                    CHECK(apply(st, in, opt, t) == (kRTrigger | kCircle));
                }
            }
        }

        // (b) swap_triggers = true, auto_fire = false -> both swapped triggers stay solid (no pulsing).
        {
            State st;
            Options opt;
            opt.modern = true;
            opt.in_gameplay = true;
            opt.auto_fire = false;
            opt.native_auto_fire = false;
            opt.twin_stick_hooks = true;
            opt.swap_triggers = true;

            Input in;
            in.has_ext_triggers = pstv;

            in.buttons = btn_primary;
            CHECK(is_fire_held(in, opt));
            for (uint64_t t = t0; t < t0 + 250000; t += 10000) {
                CHECK(apply(st, in, opt, t) == kCross);
            }

            in.buttons = btn_viral;
            CHECK(!is_fire_held(in, opt));
            for (uint64_t t = t0 + 300000; t < t0 + 550000; t += 10000) {
                CHECK(apply(st, in, opt, t) == kSquare);
            }
        }
    }

    // The quit chord keeps a shoulder visible (the settings menu's guard) and fires nothing; R1-controls.md table.
    {
        struct Row { bool ext, swap; uint32_t shoulders; bool quit; };
        const Row rows[] = {
            {false, false, kLTrigger | kRTrigger, true}, {false, true, kLTrigger | kRTrigger, true},
            {true, false, kL2 | kR2, true},              {true, true, kLTrigger | kRTrigger, true},
            {true, false, kLTrigger | kRTrigger, true},  {true, true, kL2 | kR2, true},
        };
        for (const Row& r : rows) {
            State st;
            Input in;
            Options opt;
            opt.swap_triggers = r.swap;
            opt.twin_stick_hooks = true;
            in.has_ext_triggers = r.ext;
            in.buttons = kSelect | kStart | r.shoulders;
            const uint32_t out = apply(st, in, opt, 1000000);
            CHECK((out & kRTrigger) != 0u);
            CHECK((out & (kCross | kSquare)) == 0u);
            in.buttons = 0;
            CHECK((apply(st, in, opt, 1100000) & kLTrigger) == 0u);   // no Map pulse from the released SELECT
        }
    }

    // Rear-touch Lock-On without a target lets go (150 ms, or at once with the right stick) until the finger lifts.
    {
        State st;
        Input in;
        Options opt;
        opt.twin_stick_hooks = true;
        in.rear_right = true;
        CHECK(apply(st, in, opt, 0) == kRTrigger);
        CHECK(apply(st, in, opt, 5000000) == kRTrigger);        // with a target it stays on
        in.lock_no_target = true;
        CHECK(apply(st, in, opt, 5016000) == kRTrigger);
        CHECK(apply(st, in, opt, 5165000) == kRTrigger);
        CHECK(apply(st, in, opt, 5166000) == 0u);               // 150 ms without a target
        in.lock_no_target = false;                              // the game has released the lock
        CHECK(apply(st, in, opt, 6000000) == 0u);               // still resting: still off
        in.rear_right = false;
        CHECK(apply(st, in, opt, 6016000) == 0u);
        in.rear_right = true;
        CHECK(apply(st, in, opt, 6032000) == kRTrigger);        // lifted and touched again
        in.lock_no_target = true;
        in.right_stick_moved = true;
        CHECK(apply(st, in, opt, 6048000) == 0u);               // the camera wins at once
        // A lost target that comes back within 150 ms keeps the lock.
        in.rear_right = false;
        apply(st, in, opt, 7000000);
        in.rear_right = true;
        in.right_stick_moved = false;
        CHECK(apply(st, in, opt, 7016000) == kRTrigger);
        in.lock_no_target = false;
        CHECK(apply(st, in, opt, 7100000) == kRTrigger);
        in.lock_no_target = true;
        CHECK(apply(st, in, opt, 7200000) == kRTrigger);
        // The R1 button of a pad with shoulder triggers is never dropped.
        State st2;
        Input pad;
        pad.has_ext_triggers = true;
        pad.buttons = kRTrigger;
        pad.lock_no_target = true;
        pad.right_stick_moved = true;
        CHECK(apply(st2, pad, opt, 0) == kRTrigger);
        CHECK(apply(st2, pad, opt, 1000000) == kRTrigger);
    }

    printf(bad ? "FAILED (%d)\n" : "OK\n", bad);
    return bad ? 1 : 0;
}
