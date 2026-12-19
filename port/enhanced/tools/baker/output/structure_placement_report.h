// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The report of a structure bake: the GI support that the baked structure grids give.

#pragma once

#include <filesystem>
#include <iosfwd>

namespace openrac::lighting {
struct StructurePlan;
struct FreeProbeField;

// Record same-side usable GI support from the final baked structure grids.
void report_structure_bake(
    const std::filesystem::path& output,
    const StructurePlan& plan,
    std::ostream& log,
    const FreeProbeField& free_field
);
}  // namespace openrac::lighting
