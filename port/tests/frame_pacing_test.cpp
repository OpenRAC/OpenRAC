// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame pacing (game/common/frame_pacing.h): the frame-rate cap it picks from the setting, the
// display's refresh and vsync, and when the next frame is due. The expected values are arithmetic
// on the refresh rates and steps the test gives.

#include <chrono>
#include <cmath>

#include "game/common/frame_pacing.h"
#include "tests/check.h"

namespace {

using openrac::frontend::frame_pacing::frames_between_ticks;
using openrac::frontend::frame_pacing::limit;
using openrac::frontend::frame_pacing::next_due;

// The cap follows the player's setting, the display's refresh and vsync.
void test_limit_from_setting_and_refresh() {
    CHECK(limit(120, false, true, 1.0 / 120) == 120);
    CHECK(limit(120, false, true, 1.0 / 60) == 60);
    CHECK(limit(120, false, true, 1.0 / 100) == 100);
    CHECK(limit(30, false, true, 1.0 / 120) == 30);
    CHECK(limit(120, false, false, 1.0 / 60) == 120);
    CHECK(limit(0, true, false, 1.0 / 120) == 120);
    CHECK(limit(0, false, true, 1.0 / 120) == 120);
    CHECK(limit(0, false, false, 1.0 / 60) == 0);
    CHECK(limit(120, false, true, 0) == 120);
    CHECK(limit(0, true, true, 0) == 0);
}

// Frames as fast as the tick (within 1 %) are not worth drawing between ticks; others are.
void test_frames_between_ticks() {
    CHECK(!frames_between_ticks(60, 60));
    CHECK(!frames_between_ticks(59.94, 60));
    CHECK(!frames_between_ticks(60, 60000.0 / 1001));
    CHECK(!frames_between_ticks(50, 50));
    CHECK(frames_between_ticks(60, 50));
    CHECK(frames_between_ticks(120, 60));
    CHECK(frames_between_ticks(30, 60));
    CHECK(frames_between_ticks(0, 60));
    CHECK(frames_between_ticks(60, 0));
}

// Returns the frames drawn in one second of 60 Hz ticks at the cap `cap`, each frame drawn,
// submitted and returned in 2 ms without waiting for vblank.
int frames_in_one_second(double cap) {
    using namespace std::chrono;
    const auto step = duration_cast<steady_clock::duration>(duration<double>(1.0 / cap));
    auto now = steady_clock::time_point{} + seconds(1);
    const auto start = now;
    steady_clock::time_point due{};
    int frames = 0;

    // One second of 60 Hz simulation ticks, with frames drawn between them.
    for (int tick = 0; tick < 60; ++tick) {
        const auto tick_time =
            start + duration_cast<steady_clock::duration>(duration<double>(tick / 60.0));
        const auto next_tick =
            start + duration_cast<steady_clock::duration>(duration<double>((tick + 1) / 60.0));
        now = std::max(now, tick_time) + milliseconds(1);

        // Frames run until the next tick is due; it ends on the time check or the break below.
        while (now < next_tick) {
            // A frame that is not due yet waits for its time.
            if (due > now) {
                now = due;
            }

            // The wait ran into the next tick, so the tick runs before another frame.
            if (now >= next_tick) {
                break;
            }

            const auto frame_start = now;

            now += milliseconds(2);  // draw, submit and return without waiting for vblank
            due = next_due(due, frame_start, now, step);
            ++frames;
        }
    }

    return frames;
}

// Rendering and simulation share a thread. Quick present calls must leave
// the next tick runnable, rather than appending a whole refresh wait.
void test_quick_presents_reach_the_cap() {
    // Each common refresh rate must reach its cap, give or take one frame, in one second of ticks.
    for (const int refresh : {60, 100, 120, 144}) {
        const double cap = limit(120, false, true, 1.0 / refresh);

        CHECK(std::abs(frames_in_one_second(cap) - static_cast<int>(cap)) <= 1);
    }
}

// The next frame is due one step after the last deadline, or after the frame's start for the first.
void test_next_due() {
    using namespace std::chrono;
    const auto start = steady_clock::time_point{} + seconds(1);

    CHECK(
        next_due({}, start, start + milliseconds(2), milliseconds(10)) == start + milliseconds(10)
    );
    CHECK(
        next_due(start, start + milliseconds(3), start + milliseconds(5), milliseconds(10))
        == start + milliseconds(10)
    );
    CHECK(
        next_due(start, start + seconds(1), start + seconds(1) + milliseconds(2), milliseconds(10))
        == start + seconds(1) + milliseconds(10)
    );
}

}  // namespace

int main() {
    test_limit_from_setting_and_refresh();
    test_frames_between_ticks();
    test_quick_presents_reach_the_cap();
    test_next_due();

    return openrac::test::result();
}
