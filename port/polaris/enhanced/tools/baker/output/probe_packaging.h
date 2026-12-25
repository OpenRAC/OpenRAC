// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Offline brick generation and publication of gameplay bake packages.

#pragma once

#include <filesystem>
#include <string>

#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/lighting/probe_bricks.h"

namespace openrac::lighting {
struct PlayableSurfaceSample;
struct PreparedProbeBatch;

// Expanded CPU maps and the verified free lookup, shared by reflection and hint sampling.
struct FreeProbeField {
    ProbeVolume sparse;
    ProbeVolume captures;
    ProbeBricks lookup;
};

FreeProbeField read_free_probe_field(const std::filesystem::path& directory);

// Bakes imported or free-placement bricks and publishes one lookup asset.
std::string bake_probe_brick_sidecar(
    const std::filesystem::path& directory,
    const std::filesystem::path& output,
    float radius_multiplier,
    const std::filesystem::path& free_level = {}
);
// Upgrade an existing lookup without recapturing light.
std::string hash_probe_brick_sidecar(
    const std::filesystem::path& source, const std::filesystem::path& output
);
// Adds free brick coverage on a supported, staged authoring bake.
// Returns the coverage report, or an empty string when the sparse fallback is sufficient.
std::string bake_automatic_bricks(
    const PreparedProbeBatch& batch,
    bool compress,
    BakeExecution execution,
    std::span<const BrickProbe> authored_positions = {},
    std::span<const PlayableSurfaceSample> authored_surfaces = {}
);
// Publishes a separate runtime tree from a verified full bake.
void pack_runtime_bake(
    const std::filesystem::path& source, const std::filesystem::path& output, bool diagnostics
);
}  // namespace openrac::lighting
