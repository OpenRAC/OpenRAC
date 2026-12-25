// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The baker's debug outputs: the HTML preview of a bake and the spatial placement report.

#pragma once
#include <filesystem>
#include <iosfwd>

namespace openrac::lighting {
namespace bake_detail {
struct SpatialPlacement;
}

// Writes `spatial-watershed.json` into the `bake` folder; `production` marks it as the real
// placement, not a prototype. Throws when the write fails.
void write_spatial_placement(
    const std::filesystem::path& bake,
    const bake_detail::SpatialPlacement& placement,
    bool production = true
);
// Debug-only skeleton generation; never changes placement inputs or baked assets.
void write_debug_medial(const std::filesystem::path& level, const std::filesystem::path& bake);
// Writes a prototype spatial watershed report for the debug page, when the bake has the inputs and
// no report yet.
void write_debug_spatial(const std::filesystem::path& level, const std::filesystem::path& bake);
// Writes the spatial report at `spatial_file` into `out` as JSON, or `null` when there is none.
void embed_spatial_preview(std::ostream& out, const std::filesystem::path& spatial_file);
// Writes `bake-preview.html` into the `bake` folder and returns its path; `generate_prototypes`
// also writes the debug reports when the bake did not fail.
std::filesystem::path write_debug_preview(
    const std::filesystem::path& level,
    const std::filesystem::path& bake,
    bool generate_prototypes = true,
    bool render_geometry = false
);
}  // namespace openrac::lighting
