// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The late camera latch's fade (latch_fade.h).

#include "game/common/frontend/latch_fade.h"

#include <cmath>
#include <numbers>

namespace openrac::frontend {

float angle_between(float a, float b) {
    float d = std::fmod(a - b, 2.0f * std::numbers::pi_v<float>);

    // More than half a turn one way is the shorter way round the other.
    if (d > std::numbers::pi_v<float>) {
        d -= 2.0f * std::numbers::pi_v<float>;
    } else if (d < -std::numbers::pi_v<float>) {
        d += 2.0f * std::numbers::pi_v<float>;
    }

    return d;
}

// NOLINTNEXTLINE(readability-function-size): six parameters, kept for its callers (camera_latch.cpp and its test)
float LatchFade::frame(
    float target, bool on, bool new_tick, float tick_rate, double since, bool enabled
) {
    // The first frame, or a clock that did not move, has no time to fade over.
    since = m_shown && since > 0.0 ? since : 0.0;

    // A new tick brings the rate the game's camera turned in it.
    if (new_tick) {
        m_rate = tick_rate;
    }

    m_carry *= static_cast<float>(std::exp(-since / kFadeSeconds));
    // With the latch off before and after, there is nothing to carry: the interpolated camera is
    // smooth by itself.
    const bool stepped = m_shown && (on || m_was_on) && (new_tick || on != m_was_on);

    // The step from where the heading was going to where it is now is carried, unless it is a cut.
    if (stepped) {
        const float expected = m_heading + m_rate * static_cast<float>(since);
        const float step = angle_between(expected, target);

        // A cut is shown at once: nothing carried.
        m_carry = std::abs(step) < kCutRadians ? m_carry + step : 0.0f;
    }

    // With the fade off the target shows as it is.
    if (!enabled) {
        m_carry = 0.0f;
    }

    // Between ticks, measure how fast the target turns (not from a frame long ago).
    if (!new_tick && !stepped) {
        // A gap of a tenth of a second or more is too old to measure a rate from.
        m_rate = since > 0.0 && since < 0.1
                     ? angle_between(target, m_heading) / static_cast<float>(since)
                     : 0.0f;
    }

    m_was_on = on;
    m_heading = target;
    m_shown = true;

    return target + m_carry;
}

float LatchFade::frame_known(float target, float expected, bool continues, double since) {
    // The first frame, or a clock that did not move, has no time to fade over.
    since = m_shown && since > 0.0 ? since : 0.0;
    m_carry *= static_cast<float>(std::exp(-since / kFadeSeconds));

    // Turned on just now: nothing known of the move, so the picture goes on as it turned.
    if (!continues) {
        expected = m_heading + m_rate * static_cast<float>(since);
    }

    // The first frame has no earlier heading to step from.
    if (m_shown) {
        const float step = angle_between(expected, target);

        // A cut is shown at once: nothing carried.
        m_carry = std::abs(step) < kCutRadians ? m_carry + step : 0.0f;
    }

    // A gap of a tenth of a second or more is too old to measure a rate from.
    m_rate = since > 0.0 && since < 0.1
                 ? angle_between(target, m_heading) / static_cast<float>(since)
                 : 0.0f;
    m_was_on = true;
    m_heading = target;
    m_shown = true;

    return target + m_carry;
}

bool MouseHold::frame(bool turns, bool moved, double since) {
    // A mouse that cannot turn the camera holds nothing, and starts at rest when it can again.
    if (!turns) {
        m_still = kRestSeconds;
        return false;
    }

    // A move starts the still time again; else it grows by the frame's time.
    m_still = moved ? 0.0 : m_still + (since > 0.0 ? since : 0.0);

    return m_still < kRestSeconds;
}

}  // namespace openrac::frontend
