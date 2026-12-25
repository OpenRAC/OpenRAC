// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's held arrow repeats (game/common/frontend/held_repeat.h). The expected values follow
// from its rates: a wait, then a steady or a growing count.

#include "game/common/frontend/held_repeat.h"
#include "tests/check.h"

namespace {

namespace held_repeat = openrac::frontend::held_repeat;

constexpr float kPoses = 255.0f;  // The most steps a slider has: Pose's.
constexpr float kFrame = 1.0f / 60.0f;

// A press shorter than the wait is one step only.
void test_a_short_press_does_not_repeat() {
    CHECK(held_repeat::steady(held_repeat::kDelay * 0.9f, held_repeat::kRowRate) == 0);
    CHECK(held_repeat::growing(held_repeat::kDelay * 0.9f, kPoses) == 0);
}

// A steady repeat adds its rate each second after the first repeat.
void test_a_steady_repeat_keeps_its_rate() {
    CHECK(held_repeat::steady(held_repeat::kDelay, held_repeat::kChoiceRate) == 1);
    CHECK(held_repeat::steady(held_repeat::kDelay + 1.01f, held_repeat::kChoiceRate) == 1 + 4);
}

// A long slider starts slowly and is crossed within its time.
void test_a_long_slider_is_crossed_in_time() {
    CHECK(held_repeat::growing(held_repeat::kDelay + 0.1f, kPoses) <= 3);
    CHECK(
        held_repeat::growing(held_repeat::kDelay + held_repeat::kSliderSeconds, kPoses)
        >= static_cast<int>(kPoses)
    );
}

// A short slider keeps the steady rate.
void test_a_short_slider_does_not_grow() {
    const float held = held_repeat::kDelay + 1.01f;

    CHECK(held_repeat::growing(held, 20.0f) == held_repeat::steady(held, held_repeat::kSliderRate));
}

// The count never goes back from one frame to the next.
void test_the_count_only_grows() {
    int last = 0;

    // Three seconds of frames.
    for (int i = 0; i < 180; ++i) {
        const int now = held_repeat::growing(static_cast<float>(i) * kFrame, kPoses);

        CHECK(now >= last);
        last = now;
    }
}

}  // namespace

int main() {
    test_a_short_press_does_not_repeat();
    test_a_steady_repeat_keeps_its_rate();
    test_a_long_slider_is_crossed_in_time();
    test_a_short_slider_does_not_grow();
    test_the_count_only_grows();

    return openrac::test::result();
}
