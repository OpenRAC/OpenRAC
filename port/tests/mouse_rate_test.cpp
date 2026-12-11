// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mouse's rate (platform/mouse_rate.h): a steady motion at any report rate, a mouse that
// stopped, and motion stamped after the time asked for.

#include <cmath>

#include "check.h"
#include "platform/mouse_rate.h"

namespace {

using openrac::platform::MouseRate;

// One millisecond in the nanoseconds the rate is stamped in.
constexpr std::uint64_t kMs = 1'000'000;

// Returns the x rate read at `now` from a motion of 1000 units a second, reported at `hz`.
float steady(int hz, std::uint64_t now) {
    MouseRate rate;
    const std::uint64_t step = 1'000'000'000ull / static_cast<std::uint64_t>(hz);

    // One report a step until `now`, each moving 1000 units a second over its step.
    for (std::uint64_t t = step; t <= now; t += step) {
        rate.add(t, 1000.0f / static_cast<float>(hz), 0.0f);
    }

    float vx = 0.0f;
    float vy = 0.0f;

    rate.rate(now, vx, vy);
    CHECK(vy == 0.0f);

    return vx;
}

// Checks that a steady motion reads near its true rate at any report rate, and closely at 1000 Hz.
void test_a_steady_motion() {
    // The common mouse report rates, from slow to fast.
    for (const int hz : {125, 500, 1000, 8000}) {
        CHECK(std::abs(steady(hz, 200 * kMs) - 1000.0f) < 1000.0f * 0.35f);
    }

    CHECK(std::abs(steady(1000, 200 * kMs) - 1000.0f) < 50.0f);
}

// Checks that a mouse with no report for a whole window reads as still.
void test_a_stopped_mouse() {
    MouseRate rate;

    // A report each millisecond for the first 100 ms.
    for (std::uint64_t t = 1; t <= 100; ++t) {
        rate.add(t * kMs, 1.0f, -1.0f);
    }

    float vx = 1.0f;
    float vy = 1.0f;

    rate.rate(100 * kMs + MouseRate::kWindowNs, vx, vy);
    CHECK(vx == 0.0f);
    CHECK(vy == 0.0f);
}

// Checks that a report stamped after the time asked for is left out of the rate.
void test_later_motion_is_not_counted() {
    MouseRate rate;

    rate.add(50 * kMs, 5.0f, 0.0f);
    float vx = 1.0f;
    float vy = 1.0f;

    rate.rate(40 * kMs, vx, vy);
    CHECK(vx == 0.0f);
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    test_a_steady_motion();
    test_a_stopped_mouse();
    test_later_motion_is_not_counted();
    return openrac::test::result();
}
