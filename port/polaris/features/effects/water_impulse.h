// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pushes the game gives the water surface, as the renderer takes them each tick.

#pragma once
#include <algorithm>
#include <cmath>

#include "polaris/core/math.h"

namespace openrac::renderer {
// The most impulses one tick keeps; the frontend drops any past it.
inline constexpr unsigned kWaterImpulseLimit = 16;

// A swept pressure impulse, in world units. A zero-length sweep is an explosion.
struct WaterImpulse {
    Vec3 from{}, to{};     // The ends of the sweep.
    float radius = .25f;   // The radius of the push, in world units.
    float strength = .5f;  // How hard it pushes the surface.
};

// Returns whether every coordinate of `impulse` is finite and under 100000 in size, and it has a
// radius and strength above 0 and at most 4.
inline bool valid_water_impulse(const WaterImpulse& impulse) {
    return std::all_of(
               impulse.from.begin(),
               impulse.from.end(),
               [](float x) { return std::isfinite(x) && std::abs(x) < 100000; }
           )
           && std::all_of(
               impulse.to.begin(),
               impulse.to.end(),
               [](float x) { return std::isfinite(x) && std::abs(x) < 100000; }
           )
           && std::isfinite(impulse.radius) && impulse.radius > 0 && impulse.radius <= 4
           && std::isfinite(impulse.strength) && impulse.strength > 0 && impulse.strength <= 4;
}
}  // namespace openrac::renderer
