// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Extends dense probe lattices over playable surfaces near their edges.

#pragma once

#include "enhanced/lighting/environment_bake.h"

namespace openrac::lighting {

// A dense grid the surface pass may grow.
struct DenseSurfaceGrid {
    ProbeGrid& grid;  // The grid; borrowed and grown in place.
    bool automatic;   // True for a grid placed automatically.
};

// What the surface pass added.
struct DenseSurfaceGrowth {
    std::size_t grids = 0;   // Grids grown.
    std::size_t probes = 0;  // Probes added.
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
