// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include "enhanced/lighting/environment_bake.h"

namespace openrac::lighting {

struct DenseSurfaceGrid {
    ProbeGrid& grid;
    bool automatic;
};

struct DenseSurfaceGrowth {
    std::size_t grids = 0;
    std::size_t probes = 0;
};

// Extend automatic lattices where playable surface samples land in their blend bands.
DenseSurfaceGrowth extend_dense_surface_coverage(
    const BakeScene& scene,
    std::span<const EnvironmentFloorSample> floors,
    std::span<const DenseSurfaceGrid> grids,
    std::size_t maximum_probes,
    unsigned threads
);

}  // namespace openrac::lighting
