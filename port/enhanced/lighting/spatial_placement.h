// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The spatial placement of a level's lighting volumes: the watershed field, the GI and reflection
// volume plans fitted to it, and the reflection captures placed in it.

#pragma once
#include <functional>

#include "enhanced/lighting/room_layout.h"
#include "enhanced/lighting/spatial_volume_fit.h"

namespace openrac::lighting::bake_detail {
// The spatial field and the GI and reflection volumes fitted to it.
struct SpatialPlacement {
    SpatialWatershed field;  // The spatial watershed.
    // GI grids, and reflection boxes.
    SpatialVolumePlan gi;
    SpatialVolumePlan reflection;
    float air_height = 0;      // Air reach above the floors.
    bool gi_rejected = false;  // True when the GI fit broke a limit.
};

// Builds the field over `floors` and fits GI grids at `spacing` within the probe and grid budgets,
// and reflection boxes. Calls `on_gi_failure` before throwing when the GI fit fails.
SpatialPlacement build_spatial_placement(
    const BakeScene& geometry,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    Float3 spacing,
    unsigned maximum_probes,
    unsigned maximum_grids,
    const EnvironmentBakeSettings& environment,
    const BakeExecution& execution = {1},
    const std::function<void(const SpatialPlacement&)>& on_gi_failure = {}
);
// Returns the rooms of the field's basins, giving each floor the island of its nearest cell.
RoomLayout spatial_floor_layout(
    const SpatialWatershed& field, std::vector<EnvironmentFloorSample>& floors
);
// Places the reflection captures from the spatial reflection boxes. Fills `report` and
// `influences`.
std::vector<EnvironmentProbe> place_spatial_environment_probes(
    const BakeScene& render,
    const BakeScene& collision,
    std::span<const ProbeVolume> gi,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    const SpatialPlacement& spatial,
    EnvironmentPlacementReport& report,
    std::vector<EnvironmentInfluence>& influences
);
}  // namespace openrac::lighting::bake_detail
