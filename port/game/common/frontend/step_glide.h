// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A step of one tick shown as a glide. While the game is held, a step runs one tick as any other;
// the frames after it then move from the last tick's picture to the new one over a fraction of a
// second, through the frames between ticks (the same blend as a high frame rate). Shared by the
// debug pause's Step one tick and photo mode's Next tick and slow motion. Only what is drawn
// moves: the tick and the game's memory are the same as without the glide.

#pragma once

#include <algorithm>

namespace openrac::frontend::step_glide {

inline constexpr double kStepSeconds = 0.45;  // one step: slow enough to see it move

// How a glide moves: Smooth starts and ends softly (one step); Even keeps one pace, so glides in
// a row (slow motion) join without a stop.
enum class Ease {
    Smooth,
    Even
};

// The share of the way from the last tick's picture to the new one, `since` seconds into a glide
// of `seconds`: 0 at its start, 1 at its end and after.
inline float alpha(double since, double seconds, Ease ease) {
    // A glide of no length is over at once.
    const double t = seconds > 0.0 ? std::clamp(since / seconds, 0.0, 1.0) : 1.0;
    // Smooth: a soft start and a soft end (smootherstep); Even: straight.
    const double eased = ease == Ease::Smooth ? t * t * t * (t * (t * 6.0 - 15.0) + 10.0) : t;

    return static_cast<float>(eased);
}

}  // namespace openrac::frontend::step_glide
