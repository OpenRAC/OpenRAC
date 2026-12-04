// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <filesystem>
#include <iosfwd>

namespace openrac::lighting {
struct StructurePlan;

// Record same-side usable GI support from the final baked structure grids.
void report_structure_bake(
    const std::filesystem::path& output, const StructurePlan& plan, std::ostream& log
);
}  // namespace openrac::lighting
