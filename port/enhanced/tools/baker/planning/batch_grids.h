// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Grid allocations and placement evidence shared by batch transport and validation.

#pragma once

#include <filesystem>
#include <optional>
#include <ostream>
#include <vector>

#include "enhanced/lighting/room_layout.h"
#include "enhanced/lighting/spatial_placement.h"
#include "enhanced/tools/baker/planning/brick_placement.h"
#include "enhanced/tools/baker/planning/coverage_hints.h"
#include "enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
struct ProbeBatchOptions;
struct BakeSceneExport;

// The level-wide sparse grid to bake.
struct BatchJob {
    std::filesystem::path path;                  // Output file.
    ProbeGrid grid;                              // The grid.
};

// Every grid of a level bake and the analysis behind them.
struct BatchGridPlan {
    BatchJob sparse;
    std::vector<EnvironmentFloorSample> floors;  // Floors found.
    // Spatial watershed placement, when used.
    std::optional<bake_detail::SpatialPlacement> spatial;
    std::vector<GiHintFit> hints;               // Fitted GI hints.
    StructurePlan structures;                   // Grids from structure hints.
    std::vector<BrickProbe> authored_positions;
    std::vector<PlayableSurfaceSample> authored_surfaces;
};

// Resolves grid shapes and checks output ownership before transport starts.
BatchGridPlan plan_batch_grids(
    const BakeSceneExport& exported,
    const ProbeGrid& sparse,
    const ProbeBatchOptions& options,
    const BakeExecution& execution,
    std::ostream& output
);
}  // namespace openrac::lighting
