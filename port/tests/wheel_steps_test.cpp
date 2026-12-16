// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The wheel's values as notches (platform/wheel_steps.h): a wheel's whole notches go on as they
// are, a touchpad's fine moves are scaled down, and a whole value inside a fine gesture stays fine.

#include <cstdint>

#include "check.h"
#include "platform/wheel_steps.h"

namespace {

using openrac::platform::WheelSteps;

// One millisecond in the nanoseconds the values are stamped in.
constexpr std::uint64_t kMs = 1'000'000;

// Checks that a platform without fine units passes every value on.
void test_other_platforms_unchanged() {
    WheelSteps steps(false);
    float x = 0.0f;
    float y = 0.4f;

    steps.to_notches(x, y, 10 * kMs);
    CHECK(y == 0.4f);
}

// Checks that a wheel's whole notches go on as they are on macOS.
void test_wheel_notches_unchanged() {
    WheelSteps steps(true);
    float x = 0.0f;
    float y = -1.0f;

    steps.to_notches(x, y, 10 * kMs);
    CHECK(y == -1.0f);

    // An accelerated spin gives bigger whole values; they stay notches.
    y = 3.0f;
    steps.to_notches(x, y, 20 * kMs);
    CHECK(y == 3.0f);
}

// Checks that a touchpad swipe is scaled down, its whole values too, until the gesture ends.
void test_fine_gesture_scaled() {
    WheelSteps steps(true);
    float x = 0.0f;
    float y = 0.6f;  // 6 points of the finger

    steps.to_notches(x, y, 10 * kMs);
    CHECK(y == 0.6f / WheelSteps::kFineUnitsPerNotch);

    // 10 points exactly, inside the swipe: still fine.
    y = 1.0f;
    steps.to_notches(x, y, 26 * kMs);
    CHECK(y == 1.0f / WheelSteps::kFineUnitsPerNotch);

    // A wheel's notch well after the swipe ended is a notch again.
    y = 1.0f;
    steps.to_notches(x, y, 26 * kMs + WheelSteps::kFineHoldNs);
    CHECK(y == 1.0f);
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    test_other_platforms_unchanged();
    test_wheel_notches_unchanged();
    test_fine_gesture_scaled();
    return openrac::test::result();
}
