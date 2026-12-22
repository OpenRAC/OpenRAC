// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's Panorama projection: the picture as if on the inside of an upright cylinder, so
// things near its sides are not stretched as a flat lens stretches them. It is bent from a wider
// flat picture. The angles here are half of what the picture shows across, in radians.

#pragma once

#include <array>
#include <cmath>
#include <numbers>

namespace openrac::renderer::ui::photo_projection {

// The tangent of half the flat picture's field that a panorama `half_field` wide is bent from:
// just wide enough to fill the panorama's corners.
inline float flat_tangent(float half_field) {
    return half_field / std::cos(half_field);
}

// The half field a flat picture with the half tangent `tangent` makes: flat_tangent's inverse.
inline float half_field(float tangent) {
    float low = 0.0f;
    float high = std::numbers::pi_v<float> * 0.5f;

    // Halved 24 times: as near as a float gets.
    for (int i = 0; i < 24; ++i) {
        const float middle = (low + high) * 0.5f;

        // flat_tangent grows with its angle, so the answer is on one side of the middle.
        if (flat_tangent(middle) < tangent) {
            low = middle;
        } else {
            high = middle;
        }
    }

    return (low + high) * 0.5f;
}

// Where the panorama's point `point` (0 to 1 across the picture) is in the flat picture with the
// half tangent `tangent`. The look's shader does the same (photo_look_sources.h, panorama).
inline std::array<float, 2> flat_point(std::array<float, 2> point, float tangent) {
    const float half = half_field(tangent);
    const float angle = (point[0] * 2.0f - 1.0f) * half;
    const float across = std::tan(angle) / tangent;
    const float along = (point[1] * 2.0f - 1.0f) * half / (tangent * std::cos(angle));

    return {across * 0.5f + 0.5f, along * 0.5f + 0.5f};
}

}  // namespace openrac::renderer::ui::photo_projection
