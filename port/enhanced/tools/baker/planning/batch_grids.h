// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Grid allocations and placement evidence shared by batch transport and validation.

#pragma once

#include <filesystem>
#include <optional>
#include <ostream>
#include <vector>

#include "enhanced/lighting/probe_density.h"
#include "enhanced/lighting/room_layout.h"
#include "enhanced/lighting/spatial_placement.h"
#include "enhanced/tools/baker/planning/coverage_hints.h"
#include "enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
struct ProbeBatchOptions;
struct BakeSceneExport;

// Where a dense grid came from.
enum class BatchGridKind {
    Coarse,
    Automatic,
    Authored,
    Hint
};

// One grid to bake.
struct BatchJob {
    std::filesystem::path path;                  // Output file.
    ProbeGrid grid;                              // The grid.
    std::vector<unsigned> islands{};             // Islands it covers.
    BatchGridKind kind = BatchGridKind::Coarse;  // Where it came from.
    // Index into `BatchGridPlan::structures`, for structure grids.
    std::optional<std::size_t> structure{};
};

// Every grid of a level bake and the analysis behind them.
struct BatchGridPlan {
    std::vector<BatchJob> jobs;  // Sparse grid first, then dense grids in registry order.
    std::vector<EnvironmentFloorSample> floors;  // Floors found.
    bake_detail::RoomLayout layout;              // Rooms and their medial axis.
    // Spatial watershed placement, when used.
    std::optional<bake_detail::SpatialPlacement> spatial;
    std::vector<GiHintFit> hints;               // Fitted GI hints.
    bake_detail::ProbeDensitySettings density;  // Density settings.
    StructurePlan structures;                   // Grids from structure hints.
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
