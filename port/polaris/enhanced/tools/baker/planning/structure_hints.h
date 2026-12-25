// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Structure hints: the grids planned over a level's structures, their hash, and their preview.

#pragma once

#include <filesystem>
#include <functional>
#include <ostream>
#include <span>
#include <vector>

#include "polaris/enhanced/lighting/bake.h"
#include "polaris/enhanced/lighting/bake_workers.h"

namespace openrac::lighting {
struct PlayableSurfaceSample;
struct RenderPrimitiveRange;
// Version of the structure placement; a change makes cached bakes stale.
inline constexpr unsigned kStructurePlacementVersion = 11;
// Name of the placement report file.
inline constexpr const char* kStructurePlacementReport = "structure-placement.json";

// One probe grid placed from a structure hint.
struct StructureGrid {
    ProbeGrid grid;                  // The grid.
    std::vector<std::uint8_t> mask;  // Nonzero for each probe the grid keeps.
};

// The grids and receivers planned from a level's `structure-hints.json`.
struct StructurePlan {
    std::vector<StructureGrid> grids;  // Every planned grid.

    // A point the grids must light.
    struct Receiver {
        // Point and its normal.
        Float3 position, normal;
        unsigned group;  // Hint group it belongs to.
        bool interior;   // True inside a structure.
    };

    std::vector<Receiver> receivers;  // Every receiver.
    std::string source_sha256;        // Hash of the hint file.
    std::string preview;              // Text of the placement report; empty without hints.
};

// Returns the hash of the level's hint file; empty when it has none.
std::string structure_hints_hash(const std::filesystem::path& level);
bool has_structure_render_picks(const std::filesystem::path& level);
// One component ID per render triangle. Full shared edges connect across primitive boundaries.
std::vector<std::uint32_t> render_surface_components(const BakeScene& scene);
std::vector<PlayableSurfaceSample> sample_structure_render_picks(
    const std::filesystem::path& level,
    const BakeScene& scene,
    std::span<const RenderPrimitiveRange> primitives,
    bool allow_changed_geometry = false
);

// Plans the grids for the level's hints, inside the `base` grid and the grid and probe budgets.
// Logs to `log`; an empty plan when the level has no hints.
StructurePlan plan_structure_hints(
    const std::filesystem::path& level,
    const std::filesystem::path& overrides,
    const ProbeGrid& base,
    std::size_t available_grids,
    std::ostream& log,
    unsigned maximum_probes,
    const BakeExecution& execution,
    const BakeSettings& bake_settings
);
// Writes the placement report of the level's hints into `output` and returns its path. Throws when
// the level has no hints.
std::filesystem::path preview_structure_hints(
    const std::filesystem::path& level, const std::filesystem::path& output, std::ostream& log
);
}  // namespace openrac::lighting
