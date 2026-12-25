// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests for the water simulation's window: whether it moved, and whether it can be seen.

#pragma once
#include "polaris/core/math.h"

namespace openrac::enhanced {
// Returns true when two water heights are close enough to share one simulation window.
inline bool water_window_same_height(float a, float b) {
    return std::abs(a - b) <= .5f;
}

// Conservative side-plane test, independent of reversed-depth conventions.
inline bool water_window_visible(
    const renderer::Mat4& m, const renderer::Vec3& low, const renderer::Vec3& high
) {
    // Test the box against the left, right, bottom and top clip planes.
    for (int axis = 0; axis < 2; ++axis) {
        // Both sides of the axis.
        for (const float sign : {-1.f, 1.f}) {
            float distance = m[15] + sign * m[12 + axis];

            // The box corner farthest along the plane's normal, plus half a cell.
            for (int c = 0; c < 3; ++c) {
                const float n = m[c * 4 + 3] + sign * m[c * 4 + axis];

                distance += n * (n >= 0 ? high[c] : low[c]) + .5f * std::abs(n);
            }

            // The whole box is outside this plane.
            if (distance < 0) {
                return false;
            }
        }
    }

    return true;
}
}  // namespace openrac::enhanced
