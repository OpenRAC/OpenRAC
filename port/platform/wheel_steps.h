// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// SDL's wheel values as wheel notches, for the menus. A wheel gives one unit a notch everywhere.
// A Mac touchpad does not: SDL gives a tenth of its move in points, so a light swipe was dozens of
// "notches" and threw the menu most of a page. Such moves are scaled down to the notch the menu
// knows, so the rows follow the finger.

#pragma once

#include <cmath>
#include <cstdint>

namespace openrac::platform {

// Turns SDL's wheel values into notches, telling a touchpad's fine moves from a wheel's.
//
// Copyable. Not thread-safe: one thread uses it at a time.
class WheelSteps {
public:
    // SDL units in one notch for a fine move. SDL gives 10 points of a fine move as one unit, and
    // a notch scrolls the menu about 120 points, so 12 units keep the rows under the finger.
    static constexpr float kFineUnitsPerNotch = 12.0f;
    // How long a gesture stays fine after its last fine value: the whole units that a touchpad
    // sometimes gives inside a swipe (10 points exactly) are then not taken for notches. macOS
    // sends a swipe's events, and its glide after, many times a second.
    static constexpr std::uint64_t kFineHoldNs = 300'000'000;

    // `fine_units`: this platform gives a touchpad's moves as fractions of a unit (macOS).
    // Elsewhere every value is passed on as it is.
    explicit WheelSteps(bool fine_units) : m_fine_units(fine_units) {}

    // Turns the wheel move (`x`, `y`) that came at `ns` (SDL's clock) into notches, in place.
    void to_notches(float& x, float& y, std::uint64_t ns) {
        // Wheels give whole units on this platform: nothing to change.
        if (!m_fine_units) {
            return;
        }

        // A fraction can only come from a fine move: the gesture is fine from here on.
        if (x != std::trunc(x) || y != std::trunc(y)) {
            m_fine_until = ns + kFineHoldNs;
        }

        // A wheel's whole notches go on as they are.
        if (ns >= m_fine_until) {
            return;
        }

        // Inside a fine gesture: each value counts as points, and holds the gesture on.
        m_fine_until = ns + kFineHoldNs;
        x /= kFineUnitsPerNotch;
        y /= kFineUnitsPerNotch;
    }

private:
    bool m_fine_units = false;       // This platform gives fine moves as fractions.
    std::uint64_t m_fine_until = 0;  // SDL's clock until which the gesture counts as fine.
};

}  // namespace openrac::platform
