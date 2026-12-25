// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Static render geometry conversion used by the probe scene exporter.

#pragma once
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace openrac::scene {
struct LevelData;
}

namespace openrac::lighting {

// Transport scene and conversion statistics owned by the caller.
struct BakeSceneExport;

// Appends eligible render triangles in layer order; rejects malformed primitives and positions.
using TriangleMaterial = std::pair<std::uint32_t, int>;

// Contiguous transport triangles belonging to one placed render primitive.
struct RenderPrimitiveRange {
    std::size_t first, end;
    // Whole placed object for scenery, or this primitive for terrain.
    std::size_t object_first, object_end;
};

// Fills `out` with the level's bake geometry, and `triangle_materials`, when given, with each
// triangle's model and material slot.
void append_probe_geometry(
    const scene::LevelData& level,
    BakeSceneExport& out,
    std::vector<TriangleMaterial>* triangle_materials = nullptr,
    std::vector<RenderPrimitiveRange>* render_primitives = nullptr
);

}  // namespace openrac::lighting
