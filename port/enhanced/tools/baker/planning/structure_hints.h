// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <filesystem>
#include <functional>
#include <ostream>
#include <vector>

#include "enhanced/lighting/bake.h"
#include "enhanced/lighting/bake_workers.h"

namespace openrac::lighting {
inline constexpr unsigned kStructurePlacementVersion = 10;
inline constexpr const char* kStructurePlacementReport = "structure-placement.json";

struct StructureGrid {
    ProbeGrid grid;
    std::vector<std::uint8_t> mask;
    std::function<bool(Float3, Float3)> relocation_clear;
    std::filesystem::path asset;
    unsigned group = 0;
    bool interior = false;
};

struct StructurePlan {
    std::vector<StructureGrid> grids;

    struct Receiver {
        Float3 position, normal;
        unsigned group;
        bool interior;
    };

    std::vector<Receiver> receivers;
    std::function<bool(Float3, Float3)> visible;
    std::string source_sha256;
    std::string preview;
};

std::string structure_hints_hash(const std::filesystem::path& level);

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
std::filesystem::path preview_structure_hints(
    const std::filesystem::path& level, const std::filesystem::path& output, std::ostream& log
);
}  // namespace openrac::lighting
