// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame rate cap and the time the next frame is due, two pure functions the frontend's pacing
// (frontend/interpolation.cpp) calls and the frame pacing tests check on their own.

#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>

namespace openrac::frontend::frame_pacing {

// Returns the frame rate in Hz to pace to, from the player's cap and the display's refresh.
// Zero means unlimited. VSync cannot present faster than the current display;
// explicit caps below that rate still apply. Unknown refresh leaves the cap alone.
inline double limit(double requested_hz, bool follow_display, bool vsync, double refresh_interval) {
    // The display's rate only bounds the cap when it is known and the player ties pacing to it.
    if (refresh_interval > 0.0 && (follow_display || vsync)) {
        const double display_hz = 1.0 / refresh_interval;

        // No cap of the player's own means the display's rate is the cap.
        return requested_hz > 0.0 ? std::min(requested_hz, display_hz) : display_hz;
    }

    return requested_hz;
}

// Returns whether frames between ticks are worth drawing at `rate_hz` (limit's result, 0 for no
// limit) for a game ticking `tick_hz`. Within 1 % of the tick rate (a 60 Hz display for a
// 59.94 Hz game) they are not: there are no more frames than ticks, only the game shown half a tick
// late. One frame a tick is drawn then, as at the Original frame rate.
inline bool frames_between_ticks(double rate_hz, double tick_hz) {
    return rate_hz <= 0.0 || tick_hz <= 0.0 || std::abs(rate_hz / tick_hz - 1.0) > 0.01;
}

// Returns when the next frame is due, one `step` after the last deadline.
// Schedule from the frame's start, not from a potentially asynchronous present
// return. The caller can defer a tick's picture until this deadline instead of
// sleeping after every picture and delaying the next simulation tick.
inline std::chrono::steady_clock::time_point next_due(
    std::chrono::steady_clock::time_point previous,
    std::chrono::steady_clock::time_point started,
    std::chrono::steady_clock::time_point finished,
    std::chrono::steady_clock::duration step
) {
    // The first frame, or one more than two steps late, restarts the schedule from this frame's
    // start instead of rushing frames to catch up.
    return previous.time_since_epoch().count() == 0 || finished > previous + 2 * step
               ? started + step
               : previous + step;
}

}  // namespace openrac::frontend::frame_pacing
