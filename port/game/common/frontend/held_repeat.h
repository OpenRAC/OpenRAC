// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's held arrow or D-pad direction: how many times it has repeated after a while. The
// press itself is the first step; these come after it. Pure arithmetic, no input is read here.

#pragma once

#include <cmath>

namespace openrac::frontend::held_repeat {

constexpr float kDelay = 0.35f;         // Seconds held before the first repeat.
constexpr float kRowRate = 9.0f;        // Rows a second along the list.
constexpr float kChoiceRate = 4.0f;     // Names a second of a choice: each can be read.
constexpr float kSliderRate = 10.0f;    // A slider's steps a second as its repeats begin.
constexpr float kSliderSeconds = 2.2f;  // The longest a slider of many steps takes, end to end.

// Returns the repeats after `held` seconds at a steady `rate` a second.
inline int steady(float held, float rate) {
    // Still one press.
    if (held < kDelay) {
        return 0;
    }

    return 1 + static_cast<int>(std::floor((held - kDelay) * rate));
}

// Returns the repeats after `held` seconds on a slider of `steps` steps end to end. They come
// faster the longer it is held, so a slider of any length is crossed in kSliderSeconds.
inline int growing(float held, float steps) {
    // Still one press.
    if (held < kDelay) {
        return 0;
    }

    // Past the time it takes to cross, the slider is at its end.
    const float t = std::fmin(held - kDelay, kSliderSeconds);
    const float extra = std::fmax(0.0f, steps - kSliderRate * kSliderSeconds);
    const float share = t / kSliderSeconds;

    // A short slider moves steadily until the key is let go.
    if (extra <= 0.0f) {
        return steady(held, kSliderRate);
    }

    return 1 + static_cast<int>(std::floor(kSliderRate * t + extra * share * share));
}

}  // namespace openrac::frontend::held_repeat
