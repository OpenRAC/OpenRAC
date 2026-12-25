// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Extends dense probe lattices over playable surfaces near their edges.

#pragma once

#include <optional>

#include "polaris/enhanced/lighting/environment_bake.h"

namespace openrac::lighting {
struct BrickProbe;

// Decodes authored water interfaces as receivers without adding opaque occluders.
BakeScene water_receivers(const std::filesystem::path& level);

Float3 receiver_up(Float3 position, const std::optional<Float3>& gravity_centre);

std::vector<PlayableSurfaceSample> sample_playable_surfaces(
    const bake_detail::Scene& scene,
    const BakeScene& water,
    std::span<const EnvironmentFloorSample> floors,
    const BakeExecution& execution,
    const std::optional<Float3>& gravity_centre = {}
);

// The distance beyond which the baker uses sparser surface coverage.
inline constexpr float kSurfaceApronDistance = 24;

// Share nearby camera samples only when no surface separates their positions.
std::vector<Float3> select_cutscene_viewpoints(
    const bake_detail::Scene& scene, std::span<const Float3> positions
);

// Find visible background surfaces from playable floors, plus near and far surfaces seen from
// cutscene cameras. Cast in every direction at each sampled camera position to cover camera turns.
std::vector<PlayableSurfaceSample> sample_visible_surfaces(
    const bake_detail::Scene& scene,
    const BakeScene& water,
    std::span<const EnvironmentFloorSample> floors,
    const BakeExecution& execution,
    std::span<const Float3> cutscene_cameras = {},
    const std::optional<Float3>& gravity_centre = {}
);

// Sample rendered surfaces visible from structure hint placement witnesses.
std::vector<PlayableSurfaceSample> sample_structure_surfaces(
    const bake_detail::Scene& scene, std::span<const BrickProbe> witnesses
);

}  // namespace openrac::lighting
