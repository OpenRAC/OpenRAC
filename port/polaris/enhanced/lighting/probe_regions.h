// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Legacy region sampling used by offline reflection captures, and debug volume bounds.

#pragma once
#include "polaris/enhanced/lighting/probes.h"

namespace openrac::lighting {
// Returns the distance from `point` to the grid's box; 0 inside.
float probe_region_distance(const ProbeGrid& grid, Float3 point);

// Actual field contributions after validity, boundary fading and sparse fallback.
struct ProbeRegionSupport {
    float dense = 0;   // Weight from dense regions.
    float sparse = 0;  // Weight from the sparse volume.
};

}  // namespace openrac::lighting
