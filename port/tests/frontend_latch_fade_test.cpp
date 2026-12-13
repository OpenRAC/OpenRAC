// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The late camera latch's fade (game/common/frontend/latch_fade.h) at the frame rates a player can
// have: one frame a tick (a frame cap at the tick rate), two (120 Hz on NTSC's 60 ticks), and
// fewer frames than ticks. The game's camera is a model that turns at a steady rate once the stick
// is pushed; the latch's heading is where that camera is when the frame is shown, optionally off
// by a set amount at every other tick. The picture must follow it: never freeze while the camera
// turns, never jump, and settle back on the latch's heading within a few frames.
//
// The expected bounds come from the model camera's turn a tick and the frame rates.

#include <algorithm>
#include <cmath>
#include <vector>

#include "check.h"
#include "game/common/frontend/latch_fade.h"

namespace {

using openrac::frontend::LatchFade;

constexpr double kTick = 1.0 / 60.0;  // NTSC's tick
constexpr float kTurn = 0.03f;        // the camera's turn a tick, radians (about 100° a second)

// The headings of one run, frame by frame: shown, the latch's, and whether the camera turned.
struct Run {
    // The picture's heading, then the latch's, one a frame.
    std::vector<float> shown, target;
    // Whether the camera turned, one a frame.
    std::vector<bool> turning;
};

// Frames every `frame` seconds for `seconds`, the stick pushed from `push` seconds on. `miss`:
// how far the latch's heading is off at every other tick.
Run run(double frame, double seconds, double push, float miss = 0.0f, bool enabled = true) {
    LatchFade fade;
    Run r;
    long last_tick = -1;
    float omega = 0.0f;  // the camera's turn in the kept tick

    // One frame every `frame` seconds until `seconds` have passed.
    for (double t = 0.0; t < seconds; t += frame) {
        const long tick = static_cast<long>(std::floor(t / kTick));
        const bool turning = t >= push;
        const bool new_tick = tick != last_tick;

        // The turn rate is set once a tick, from the tick the game keeps.
        if (new_tick) {
            // Turned all through the kept tick: pushed by the tick before it began.
            omega = static_cast<double>(tick - 1) * kTick >= push ? kTurn : 0.0f;
        }

        // Where the game's camera is at t, and the latch's guess of it.
        const float camera = turning ? static_cast<float>((t - push) / kTick) * kTurn : 0.0f;
        const float target = camera + (turning ? miss * static_cast<float>(tick % 2) : 0.0f);

        r.shown.push_back(fade.frame(
            target,
            turning,
            new_tick,
            omega / static_cast<float>(kTick),
            last_tick < 0 ? 0.0 : frame,
            enabled
        ));
        r.target.push_back(target);
        r.turning.push_back(turning);
        last_tick = tick;
    }

    return r;
}

// While the camera turns (after `settle` frames), each frame's picture moves on from the last
// one's, by no more than `most` radians.
bool moves_on(const Run& r, std::size_t settle, float most) {
    std::size_t first = 0;

    // Skips the frames before the stick was pushed.
    while (first < r.turning.size() && !r.turning[first]) {
        ++first;
    }

    // Each frame after the settling ones is checked against the one before.
    for (std::size_t i = first + settle + 1; i < r.shown.size(); ++i) {
        const float step = r.shown[i] - r.shown[i - 1];

        // A picture that stands still, goes back or jumps fails.
        if (step <= 0.0f || step > most) {
            return false;
        }
    }

    return true;
}

// The largest difference between the picture and the latch's heading over the last `frames`.
float off_at_end(const Run& r, std::size_t frames) {
    float most = 0.0f;

    // Only the last `frames` frames count.
    for (std::size_t i = r.shown.size() - frames; i < r.shown.size(); ++i) {
        most = std::max(most, std::abs(r.shown[i] - r.target[i]));
    }

    return most;
}

// One frame a tick (the frame cap at 60 on NTSC's 60 ticks): the regression. The picture stood
// still while the stick was held, its step to the camera carried each frame, and jumped once the
// step grew to a cut.
void test_one_frame_a_tick_follows_the_camera() {
    // The stick is pushed at different points of a tick.
    for (const double phase : {0.0, 0.3, 0.7}) {
        const Run r = run(kTick, 2.0, kTick * (10.0 + phase));

        CHECK(moves_on(r, 1, 2.0f * kTurn));
        CHECK(off_at_end(r, 30) < 0.002f);
    }
}

// Two frames a tick (120 Hz on 60 ticks) and other rates over the tick rate.
void test_more_frames_than_ticks_follow_the_camera() {
    // Each frame rate over the tick rate.
    for (const double rate : {120.0, 144.0, 90.0, 75.0}) {
        const Run r = run(1.0 / rate, 2.0, 0.2);

        CHECK(moves_on(r, 1, 2.0f * kTurn));
        CHECK(off_at_end(r, 30) < 0.002f);
    }
}

// Fewer frames than ticks: some ticks have no frame of their own.
void test_ticks_without_a_frame_follow_the_camera() {
    // Each frame rate under the tick rate.
    for (const double rate : {50.0, 45.0, 30.0}) {
        const Run r = run(1.0 / rate, 2.0, 0.2);

        CHECK(moves_on(r, 1, 3.0f * kTurn * static_cast<float>(60.0 / rate)));
        CHECK(off_at_end(r, 20) < 0.002f);
    }
}

// A guess missed by a little at every other tick: the step is carried and fades, so that the
// picture keeps moving on and never jumps by more than a frame's turn and the miss.
void test_a_missed_guess_fades() {
    // A frame a tick, and two frames a tick.
    for (const double rate : {60.0, 120.0}) {
        const float miss = 0.01f;
        const Run r = run(1.0 / rate, 2.0, 0.2, miss);

        CHECK(moves_on(r, 3, kTurn + miss));
        CHECK(off_at_end(r, 30) <= miss + 0.002f);
    }
}

// Lets the stick go halfway through a second of frames at `rate`, and checks that no frame
// jumps and the carried step is gone at the end.
void check_letting_go_at(double rate) {
    LatchFade fade;
    const float lead = 0.04f;  // the latch's turn ahead of the interpolated camera
    const double frame = 1.0 / rate;
    float last = 0.0f;
    bool first = true;
    long last_tick = -1;

    // One second of frames, the stick held for the first half.
    for (double t = 0.0; t < 1.0; t += frame) {
        const long tick = static_cast<long>(std::floor(t / kTick));
        const bool on = t < 0.5;
        // The interpolated camera stops turning as the latch's heading does.
        const float camera = static_cast<float>(std::min(t, 0.5) / kTick) * kTurn;
        const float target = camera + (on ? lead : 0.0f);

        const float shown = fade.frame(
            target,
            on,
            tick != last_tick,
            on ? kTurn / static_cast<float>(kTick) : 0.0f,
            first ? 0.0 : frame,
            true
        );

        // The first frame has no frame before it to compare with.
        CHECK(
            first || std::abs(shown - last) <= kTurn * static_cast<float>(frame / kTick) + 0.001f
        );

        last = shown;
        first = false;
        last_tick = tick;
    }

    CHECK(std::abs(fade.carry()) < 0.001f);
}

// The stick let go: the latch goes off and its heading falls back to the interpolated camera's,
// which is behind it by the latch's lead. The picture comes back to it without a jump.
void test_letting_go_fades_back() {
    // A frame a tick, and two frames a tick.
    for (const double rate : {60.0, 120.0}) {
        check_letting_go_at(rate);
    }
}

// A cut (another camera): shown at once.
void test_a_cut_is_not_carried() {
    LatchFade fade;

    fade.frame(0.0f, true, true, 0.0f, 0.0, true);
    CHECK(fade.frame(2.0f, true, true, 0.0f, kTick, true) == 2.0f);
    CHECK(fade.carry() == 0.0f);
}

// The setting off: the latch's heading as it is.
void test_off_shows_the_target() {
    const Run r = run(kTick, 1.0, 0.2, 0.01f, false);

    // Every frame shows the latch's heading unchanged.
    for (std::size_t i = 0; i < r.shown.size(); ++i) {
        CHECK(r.shown[i] == r.target[i]);
    }
}

// The mouse turning the camera itself (frame_known): a quick flick, at 60 frames a second (one a
// tick) and at 144, read by the ticks as the frames go. The picture is the kept tick's camera
// turned on by the motion not read yet, and it must show every bit of the motion at once: no
// easing. `game_step`: the game also turns the camera by itself at one tick, which fades.
std::vector<float> mouse_run(double frame, float game_step, std::vector<float>* targets) {
    LatchFade fade;
    std::vector<float> shown;
    long last_tick = -1;
    float kept = 0.0f;       // the kept tick's camera heading
    float pending = 0.0f;    // the motion's turn the ticks have not read
    float last_kept = 0.0f;  // the kept heading the last frame showed

    // Frames until half a second has passed.
    for (int i = 0; i * frame < 0.5; ++i) {
        const double t = i * frame + 1e-9;

        // A flick: still, then fast for 60 ms, then still.
        pending += t > 0.1 && t < 0.16 ? 0.02f : 0.0f;
        const long tick = static_cast<long>(std::floor(t / kTick));
        float tick_yaw = 0.0f;

        // A new tick reads the pending motion; at tick 15 the game adds its own step.
        if (tick != last_tick && last_tick >= 0) {
            tick_yaw = pending;
            kept += pending + (tick == 15 ? game_step : 0.0f);
            pending = 0.0f;
        }

        last_tick = tick;
        const float target = kept + pending;

        targets->push_back(target);
        shown.push_back(fade.frame_known(target, last_kept + tick_yaw + pending, i > 0, frame));
        last_kept = kept;
    }

    return shown;
}

// Runs the mouse's flick with a frame every `frame` seconds and checks that every frame shows the
// whole motion at once.
void check_mouse_not_eased_at(double frame) {
    std::vector<float> targets;
    const std::vector<float> shown = mouse_run(frame, 0.0f, &targets);

    // Every frame shows the whole motion at once.
    for (std::size_t i = 0; i < shown.size(); ++i) {
        CHECK(std::abs(shown[i] - targets[i]) < 1e-5f);
    }
}

// Checks that the mouse's motion is shown at once, with no easing, at 60 and 144 frames a second.
void test_the_mouse_is_not_eased() {
    // Each frame rate in turn.
    for (const double frame : {kTick, 1.0 / 144.0}) {
        check_mouse_not_eased_at(frame);
    }
}

// Checks that a step the game makes under the mouse is held back, then faded in.
void test_the_game_turning_under_the_mouse_fades() {
    std::vector<float> targets;
    const std::vector<float> shown = mouse_run(kTick, 0.05f, &targets);
    const std::size_t at = 15;

    CHECK(std::abs(shown[at] - (targets[at] - 0.05f)) < 1e-5f);   // the game's step held back
    CHECK(std::abs(shown[at + 10] - targets[at + 10]) < 0.005f);  // then faded in
}

// The mouse taking over from another camera turn (the stick's latch, a pause): its expected place
// is not known, so the step to the mouse's picture fades as any other.
void test_the_mouse_taking_over_fades() {
    LatchFade fade;

    fade.frame(0.0f, true, true, 0.0f, 0.0, true);
    CHECK(std::abs(fade.frame_known(0.3f, 0.3f, false, kTick)) < 1e-5f);
    CHECK(std::abs(fade.carry() + 0.3f) < 1e-5f);
}

// A gamepad player's mouse lies still: it never has the picture, so the stick keeps its latch when
// it comes back to rest. A mouse that moves has it, and lets go a moment after it stops.
void test_a_still_mouse_leaves_the_picture() {
    using openrac::frontend::MouseHold;
    MouseHold hold;

    // Two seconds of a mouse lying still never take the picture.
    for (int i = 0; i < 120; ++i) {
        CHECK(!hold.frame(true, false, kTick));
    }

    CHECK(hold.frame(true, true, kTick));

    // The picture stays with the mouse until its rest time is nearly over.
    for (double t = kTick; t < MouseHold::kRestSeconds - 0.01; t += kTick) {
        CHECK(hold.frame(true, false, kTick));
    }

    // A few more still frames pass the rest time.
    for (int i = 0; i < 3; ++i) {
        hold.frame(true, false, kTick);
    }

    CHECK(!hold.frame(true, false, kTick));
    // The mouse may not turn the camera (a swing, another camera): let go at once.
    CHECK(hold.frame(true, true, kTick));
    CHECK(!hold.frame(false, true, kTick));
    CHECK(!hold.frame(true, false, kTick));
}

}  // namespace

int main() {
    test_a_still_mouse_leaves_the_picture();
    test_the_mouse_taking_over_fades();
    test_the_mouse_is_not_eased();
    test_the_game_turning_under_the_mouse_fades();
    test_one_frame_a_tick_follows_the_camera();
    test_more_frames_than_ticks_follow_the_camera();
    test_ticks_without_a_frame_follow_the_camera();
    test_a_missed_guess_fades();
    test_letting_go_fades_back();
    test_a_cut_is_not_carried();
    test_off_shows_the_target();

    return openrac::test::result();
}
