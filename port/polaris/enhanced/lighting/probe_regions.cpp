// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Legacy region sampling for offline reflection captures and debug volume bounds.

#include "polaris/enhanced/lighting/probe_regions.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace openrac::lighting {
float probe_region_distance(const ProbeGrid& grid, Float3 point) {
    float squared = 0;

    // Relative to the origin.
    for (unsigned a = 0; a < 3; ++a) {
        point[a] -= grid.origin[a];
    }

    point = grid.frame.to_local(point);

    // Check each axis.
    for (unsigned a = 0; a < 3; ++a) {
        // A non-finite point is infinitely far.
        if (!std::isfinite(point[a])) {
            return std::numeric_limits<float>::infinity();
        }

        const float end = grid.spacing[a] * float(grid.dimensions[a] - 1);
        const float d = std::max({-point[a], point[a] - end, 0.0f});

        squared += d * d;
    }

    return std::sqrt(squared);
}

}  // namespace openrac::lighting
