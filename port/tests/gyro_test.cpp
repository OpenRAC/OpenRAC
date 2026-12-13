// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Gyro aiming (platform/gyro.h): a turn of the controller turns the camera by as much times the
// sensitivity; the resting offset is learnt while it lies still, not while it turns slowly; the
// spaces pick the right twist; the button and the dead zone gate it.
//
// The expected values are arithmetic on the rates and times each test feeds in.

#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

#include "platform/gyro.h"
#include "tests/check.h"

namespace {

using openrac::platform::GyroAim;
using openrac::platform::GyroButtonAction;
using openrac::platform::GyroOptions;
using openrac::platform::GyroSpace;
using openrac::platform::Vec3f;

constexpr std::uint64_t kStepNs = 4'000'000;  // 250 samples a second, a DualShock 4's rate
// The time between samples, in seconds.
constexpr float kStep = 0.004f;

// Returns whether `a` and `b` differ by `eps` or less.
bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

// Returns options with gyro aiming on, sensitivity 1 both ways and no calibration.
GyroOptions on() {
    GyroOptions o;

    o.enabled = true;
    o.sensitivity_x = 1.0f;
    o.sensitivity_y = 1.0f;
    o.auto_calibrate = false;

    return o;
}

// `n` samples of `rate` from `ns` on.
std::uint64_t feed(GyroAim& g, Vec3f rate, int n, std::uint64_t ns) {
    // Each sample comes one step after the one before.
    for (int i = 0; i < n; ++i) {
        ns += kStepNs;
        g.gyro(rate, ns);
    }

    return ns;
}

// Checks that a turn of the controller turns the camera as much, times the sensitivity.
void test_turn_is_the_controllers() {
    GyroAim g;
    GyroOptions o = on();

    o.space = GyroSpace::Yaw;
    g.set_options(o);
    // A quarter turn left in a second: the camera turns a quarter turn left.
    const float rate = std::numbers::pi_v<float> / 2.0f;

    feed(g, {0.0f, rate, 0.0f}, 251, 0);  // the first sample only starts the clock
    float yaw = 0.0f;
    float pitch = 0.0f;

    g.take(yaw, pitch);
    CHECK(near(yaw, rate, 0.01f));
    CHECK(near(pitch, 0.0f));
    // Taken: nothing more until it moves.
    g.take(yaw, pitch);
    CHECK(yaw == 0.0f);

    // Sensitivity 2 and inverted up and down.
    o.sensitivity_y = 2.0f;
    o.invert_y = true;
    g.set_options(o);
    feed(g, {0.5f, 0.0f, 0.0f}, 250, 10'000'000'000ull);
    g.take(yaw, pitch);
    CHECK(near(pitch, -2.0f * 0.5f * 249.0f * kStep, 0.01f));
}

// Checks that a gap between samples, as from a lost link, is not counted as a turn.
void test_gap_is_not_motion() {
    GyroAim g;

    g.set_options(on());
    const std::uint64_t ns = feed(g, {0.0f, 1.0f, 0.0f}, 2, 0);
    float yaw = 0.0f;
    float pitch = 0.0f;

    g.take(yaw, pitch);
    // A second without samples (a lost link), then one: no turn for the gap.
    g.gyro({0.0f, 1.0f, 0.0f}, ns + 1'000'000'000ull);
    g.take(yaw, pitch);
    CHECK(yaw == 0.0f);
}

// Checks that the resting offset is learnt while the controller lies still.
void test_calibrates_when_still() {
    GyroAim g;
    GyroOptions o = on();

    o.auto_calibrate = true;
    o.space = GyroSpace::Yaw;
    g.set_options(o);
    // Lying on the desk with a drift of 0.03 rad/s on y, and a little noise.
    std::uint64_t ns = 0;

    // Each of the 500 samples is the drift plus noise that flips sign every sample.
    for (int i = 0; i < 500; ++i) {
        const float noise = (i % 2 == 0 ? 1.0f : -1.0f) * 0.004f;

        ns += kStepNs;
        g.gyro({noise, 0.03f + noise, -noise}, ns);
    }

    CHECK(g.calibrated());
    CHECK(near(g.offset().y, 0.03f, 0.002f));
    float yaw = 0.0f;
    float pitch = 0.0f;

    g.take(yaw, pitch);
    // Still drifting: now it barely turns.
    feed(g, {0.0f, 0.03f, 0.0f}, 250, ns);
    g.take(yaw, pitch);
    CHECK(std::fabs(yaw) < 0.002f);
}

// Checks that a steady slow turn or a shake is not learnt as the resting offset.
void test_shake_or_turn_is_not_still() {
    GyroAim g;
    GyroOptions o = on();

    o.auto_calibrate = true;
    g.set_options(o);
    // A slow but steady turn (0.2 rad/s, over kMaxOffset) is not learnt as drift.
    feed(g, {0.0f, 0.2f, 0.0f}, 1000, 0);
    CHECK(!g.calibrated());
    // Nor is a hand's shake.
    GyroAim h;

    h.set_options(o);
    std::uint64_t ns = 0;

    // The hand shakes 0.05 rad/s one way, then back, every ten samples.
    for (int i = 0; i < 1000; ++i) {
        ns += kStepNs;
        h.gyro({0.0f, (i % 10 < 5) ? 0.05f : -0.05f, 0.0f}, ns);
    }

    CHECK(!h.calibrated());
}

// Checks that each space turns the camera with the right twist of the controller.
void test_spaces() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    // Roll: leaning the controller left (counter-clockwise about z) turns left.
    GyroAim roll;
    GyroOptions o = on();

    o.space = GyroSpace::Roll;
    roll.set_options(o);
    feed(roll, {0.0f, 0.0f, 1.0f}, 101, 0);
    roll.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));

    // Player space, the controller stood on its end (up is its z): its z twist is the turn.
    GyroAim player;

    o.space = GyroSpace::Player;
    player.set_options(o);
    player.accel({0.0f, 0.0f, 9.8f});
    feed(player, {0.0f, 0.0f, 1.0f}, 101, 0);
    player.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));
    // Held flat, the same twist is a roll, not a turn.
    GyroAim flat;

    flat.set_options(o);
    flat.accel({0.0f, 9.8f, 0.0f});
    feed(flat, {0.0f, 0.0f, 1.0f}, 101, 0);
    flat.take(yaw, pitch);
    CHECK(near(yaw, 0.0f));
    // Held at 45 degrees, the relaxed turn still gives (nearly) the whole of it.
    GyroAim tilted;

    tilted.set_options(o);
    tilted.accel({0.0f, 6.93f, 6.93f});
    feed(tilted, {0.0f, 0.7071f, 0.7071f}, 101, 0);
    tilted.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));
    // No accelerometer: as Yaw.
    GyroAim none;

    none.set_options(o);
    feed(none, {0.0f, 1.0f, 0.0f}, 101, 0);
    none.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));
}

// Checks that the gyro button enables, pauses or toggles aiming as set.
void test_button() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions o = on();

    o.button = 15;  // any button
    o.button_action = GyroButtonAction::Enable;
    GyroAim g;

    g.set_options(o);
    g.button(false);
    feed(g, {0.0f, 1.0f, 0.0f}, 101, 0);
    g.take(yaw, pitch);
    CHECK(yaw == 0.0f);
    g.button(true);
    feed(g, {0.0f, 1.0f, 0.0f}, 101, 1'000'000'000ull);
    g.take(yaw, pitch);
    CHECK(yaw > 0.3f);

    // Pause: off while held.
    o.button_action = GyroButtonAction::Pause;
    g.set_options(o);
    g.button(true);
    feed(g, {0.0f, 1.0f, 0.0f}, 101, 2'000'000'000ull);
    g.take(yaw, pitch);
    CHECK(yaw == 0.0f);

    // Toggle: each press flips it.
    o.button_action = GyroButtonAction::Toggle;
    GyroAim t;

    t.set_options(o);
    t.button(false);
    CHECK(!t.aiming());
    t.button(true);
    CHECK(t.aiming());
    t.button(true);
    CHECK(t.aiming());
    t.button(false);
    t.button(true);
    CHECK(!t.aiming());

    // Off in the options: nothing.
    GyroAim off;

    off.set_options(GyroOptions{});
    feed(off, {0.0f, 1.0f, 0.0f}, 101, 0);
    off.take(yaw, pitch);
    CHECK(yaw == 0.0f);
}

// Checks that the dead zone drops small turns and that smoothing keeps the total turn.
void test_dead_zone_and_smoothing() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions o = on();

    o.space = GyroSpace::Yaw;
    o.dead_zone = 0.05f;
    GyroAim g;

    g.set_options(o);
    feed(g, {0.0f, 0.04f, 0.0f}, 101, 0);
    g.take(yaw, pitch);
    CHECK(yaw == 0.0f);
    feed(g, {0.0f, 1.05f, 0.0f}, 101, 1'000'000'000ull);
    g.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));

    // Smoothing: a fast turn goes straight through, a slow one comes out the same in the end.
    o.dead_zone = 0.0f;
    o.smoothing = 0.2f;
    GyroAim s;

    s.set_options(o);
    feed(s, {0.0f, 1.0f, 0.0f}, 101, 0);
    s.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));
    feed(s, {0.0f, 0.05f, 0.0f}, 501, 1'000'000'000ull);
    s.take(yaw, pitch);
    CHECK(near(yaw, 0.1f, 0.01f));
}

// Checks that space and button action names are read, with the defaults for unknown names.
void test_parse() {
    CHECK(openrac::platform::gyro_space_from("roll") == GyroSpace::Roll);
    CHECK(openrac::platform::gyro_space_from("yaw") == GyroSpace::Yaw);
    CHECK(openrac::platform::gyro_space_from("local") == GyroSpace::Local);
    CHECK(openrac::platform::gyro_space_from("") == GyroSpace::Player);
    CHECK(openrac::platform::gyro_button_action_from("pause") == GyroButtonAction::Pause);
    CHECK(openrac::platform::gyro_button_action_from("x") == GyroButtonAction::Enable);
}

// What a driver or a player may throw at it: the tests from here to test_a_held_toggle_flips_once.

// A NaN or infinite sample is dropped: no turn, and the offset and smoothing stay clean.
void test_a_sample_not_a_number_is_dropped() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    const float nan = std::nanf("");
    const float inf = std::numeric_limits<float>::infinity();
    GyroOptions o = on();

    o.space = GyroSpace::Player;
    o.smoothing = 0.2f;
    o.auto_calibrate = true;
    GyroAim g;

    g.set_options(o);
    g.accel({nan, 9.8f, 0.0f});
    CHECK(!g.has_gravity());
    std::uint64_t ns = feed(g, {nan, 1.0f, 0.0f}, 50, 0);

    ns = feed(g, {0.0f, inf, 0.0f}, 50, ns);
    g.take(yaw, pitch);
    CHECK(yaw == 0.0f && pitch == 0.0f);
    feed(g, {0.0f, 1.0f, 0.0f}, 101, ns);
    g.take(yaw, pitch);
    CHECK(std::isfinite(yaw) && near(yaw, 0.4f, 0.02f));
}

// The clock going back, or standing still, is no motion.
void test_a_clock_going_back_is_no_motion() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroAim back;

    back.set_options(on());
    back.gyro({0.0f, 1.0f, 0.0f}, 1'000'000'000ull);
    back.gyro({0.0f, 1.0f, 0.0f}, 500'000'000ull);
    back.gyro({0.0f, 1.0f, 0.0f}, 500'000'000ull);
    back.take(yaw, pitch);
    CHECK(yaw == 0.0f);
}

// A sensitivity below zero (a hand-edited settings file) turns nothing, never backwards.
void test_a_sensitivity_below_zero_turns_nothing() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions neg = on();

    neg.sensitivity_x = -3.0f;
    neg.sensitivity_y = -3.0f;
    GyroAim n;

    n.set_options(neg);
    feed(n, {1.0f, 1.0f, 0.0f}, 101, 0);
    n.take(yaw, pitch);
    CHECK(yaw == 0.0f && pitch == 0.0f);
}

// Invert horizontal: left turns right.
void test_invert_x_turns_the_other_way() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions inv = on();

    inv.space = GyroSpace::Yaw;
    inv.invert_x = true;
    GyroAim i;

    i.set_options(inv);
    feed(i, {0.0f, 1.0f, 0.0f}, 101, 0);
    i.take(yaw, pitch);
    CHECK(near(yaw, -0.4f, 0.01f));
}

// Free fall (a gravity near zero): player space falls back to yaw, no division by zero.
void test_free_fall_falls_back_to_yaw() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions ps = on();

    ps.space = GyroSpace::Player;
    GyroAim fall;

    fall.set_options(ps);
    fall.accel({0.0f, 0.0f, 0.0f});
    feed(fall, {0.0f, 1.0f, 0.0f}, 101, 0);
    fall.take(yaw, pitch);
    CHECK(near(yaw, 0.4f, 0.01f));
}

// Upside down (gravity along -y): turning left still turns left in player space? The way up is
// the controller's -y, so its +y twist is a turn right: what the player sees.
void test_upside_down_turns_as_the_player_sees() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions ps = on();

    ps.space = GyroSpace::Player;
    GyroAim flipped;

    flipped.set_options(ps);
    flipped.accel({0.0f, -9.8f, 0.0f});
    feed(flipped, {0.0f, 1.0f, 0.0f}, 101, 0);
    flipped.take(yaw, pitch);
    CHECK(near(yaw, -0.4f, 0.01f));
}

// A dead zone exactly at the speed: nothing.
void test_a_dead_zone_at_the_speed_drops_it() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroOptions dz = on();

    dz.space = GyroSpace::Yaw;
    dz.dead_zone = 0.5f;
    GyroAim d;

    d.set_options(dz);
    feed(d, {0.0f, 0.5f, 0.0f}, 101, 0);
    d.take(yaw, pitch);
    CHECK(yaw == 0.0f);
}

// reset() keeps the options and forgets what it learnt.
void test_reset_keeps_the_options() {
    GyroOptions cal = on();

    cal.auto_calibrate = true;
    GyroAim r;

    r.set_options(cal);
    feed(r, {0.0f, 0.03f, 0.0f}, 500, 0);
    CHECK(r.calibrated());
    r.reset();
    CHECK(!r.calibrated());
    CHECK(r.options().auto_calibrate && r.options().enabled);
}

// A second still spell moves the offset halfway to its mean, not all the way.
void test_a_second_still_spell_moves_the_offset_halfway() {
    GyroOptions cal = on();

    cal.auto_calibrate = true;
    GyroAim twice;

    twice.set_options(cal);
    std::uint64_t ns = feed(twice, {0.0f, 0.02f, 0.0f}, 400, 0);

    CHECK(near(twice.offset().y, 0.02f, 0.001f));
    ns = feed(twice, {0.3f, 0.3f, 0.0f}, 5, ns);  // picked up: a new window starts
    feed(twice, {0.0f, 0.06f, 0.0f}, 400, ns);
    CHECK(near(twice.offset().y, 0.04f, 0.002f));
}

// Turned off in the options mid-turn: nothing more, and back on it carries no stale motion.
void test_turned_off_carries_no_stale_motion() {
    float yaw = 0.0f;
    float pitch = 0.0f;
    GyroAim off;
    GyroOptions sw = on();

    sw.smoothing = 0.5f;
    off.set_options(sw);
    std::uint64_t ns = feed(off, {0.0f, 0.1f, 0.0f}, 100, 0);

    off.take(yaw, pitch);
    sw.enabled = false;
    off.set_options(sw);
    ns = feed(off, {0.0f, 0.1f, 0.0f}, 100, ns);
    off.take(yaw, pitch);
    CHECK(yaw == 0.0f);
    sw.enabled = true;
    off.set_options(sw);
    feed(off, {0.0f, 0.0f, 0.0f}, 2, ns);
    off.take(yaw, pitch);
    CHECK(std::fabs(yaw) < 1e-5f);
}

// Toggle: a held button does not flip again on each sample; the button unset means always on.
void test_a_held_toggle_flips_once() {
    GyroOptions tg = on();

    tg.button = 20;
    tg.button_action = GyroButtonAction::Toggle;
    GyroAim t;

    t.set_options(tg);

    // The button reported held for ten samples flips aiming once.
    for (int k = 0; k < 10; ++k) {
        t.button(true);
    }

    CHECK(t.aiming());
    tg.button = -1;
    t.set_options(tg);
    t.button(false);
    CHECK(t.aiming());
}

// The test below pins today's behaviour of GyroAim::gyro before a refactor splits it.

// Local space: the turn is the twist about y and about z added, so both at 1 rad/s turn twice as
// fast as either.
void test_local_space_adds_the_two_twists() {
    GyroAim g;
    GyroOptions o = on();

    o.space = GyroSpace::Local;
    g.set_options(o);
    feed(g, {0.0f, 1.0f, 1.0f}, 101, 0);  // the first sample only starts the clock
    float yaw = 0.0f;
    float pitch = 0.0f;

    g.take(yaw, pitch);
    CHECK(near(yaw, 2.0f * 100.0f * kStep, 0.01f));
    CHECK(near(pitch, 0.0f));
}

}  // namespace

int main() {
    test_turn_is_the_controllers();
    test_gap_is_not_motion();
    test_calibrates_when_still();
    test_shake_or_turn_is_not_still();
    test_spaces();
    test_button();
    test_dead_zone_and_smoothing();
    test_parse();
    test_a_sample_not_a_number_is_dropped();
    test_a_clock_going_back_is_no_motion();
    test_a_sensitivity_below_zero_turns_nothing();
    test_invert_x_turns_the_other_way();
    test_free_fall_falls_back_to_yaw();
    test_upside_down_turns_as_the_player_sees();
    test_a_dead_zone_at_the_speed_drops_it();
    test_reset_keeps_the_options();
    test_a_second_still_spell_moves_the_offset_halfway();
    test_turned_off_carries_no_stale_motion();
    test_a_held_toggle_flips_once();
    test_local_space_adds_the_two_twists();

    return openrac::test::result();
}
