// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Placement and coverage checks for the brick GI baker.

#pragma once

#include <optional>

#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/lighting/probe_bricks.h"

namespace openrac::lighting {
struct PreparedProbeBatch;
struct PlayableSurfaceSample;
struct EnvironmentFloorSample;

struct BrickFloor {
    Float3 position;
    int basin;
    float clearance;
    bool swimming;
};

struct SurfaceCoverage {
    std::size_t samples = 0;         // Rendered surface witnesses.
    std::size_t missing_before = 0;  // Unsupported by the initial floor positions.
    std::size_t missing_after = 0;   // Unsupported after relocation and validity checks.
};

struct FreeSurfaceReport {
    std::optional<Float3> gravity_centre;
    SurfaceCoverage floors, walls, ceilings;  // Grouped by the direction the receiver faces.
    SurfaceCoverage distant;                  // Surfaces beyond the local apron.
    SurfaceCoverage water;                    // Authored water interfaces.
    SurfaceCoverage cutscene;                 // Near and far surfaces visible from scene cameras.
    SurfaceCoverage authored;                 // Render surfaces explicitly picked for coverage.
    float farthest_surface = 0;               // Farthest sightline with a surface hit.
    std::size_t added = 0;                    // Added captures before bake validity checks.
    std::size_t distant_added = 0;            // Positions seeded by distant surfaces.
    std::size_t cutscene_views = 0;           // Sampled cutscene camera positions.
    std::size_t cutscene_added = 0;           // Positions seeded by cutscene surfaces.

    // Choose the report row for a cutscene, water, distant or local receiver.
    SurfaceCoverage& for_surface(const PlayableSurfaceSample& surface);
};

// Load the registered playable floor witnesses, if any.
std::vector<BrickFloor> brick_floors(const std::filesystem::path& root);
std::vector<BrickFloor> brick_floors(std::span<const EnvironmentFloorSample> floors);
// Append a new capture volume and return its surviving relocated probes.
std::vector<BrickProbe> bake_free_captures(
    std::span<const BrickFloor> floors,
    const std::filesystem::path& level,
    const std::filesystem::path& root,
    std::vector<ProbeVolume>& volumes,
    float radius_multiplier,
    FreeSurfaceReport& report,
    ProbeBricks& lookup,
    ProbeBrickStats& stats,
    bool automatic = false,
    BakeExecution execution = {},
    const std::filesystem::path& overrides = {},
    std::span<const BrickProbe> authored_positions = {},
    std::span<const PlayableSurfaceSample> authored_surfaces = {},
    const PreparedProbeBatch* batch = nullptr
);
// Count uncovered floor queries and compare a subset with a brute force reference.
std::size_t audit_brick_floors(
    const ProbeBricks& bricks,
    std::span<const BrickProbe> probes,
    std::span<const BrickFloor> floors,
    const std::optional<Float3>& gravity_centre
);
}  // namespace openrac::lighting
