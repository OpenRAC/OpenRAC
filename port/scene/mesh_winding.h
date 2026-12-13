// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Repairing the triangle winding of a level's meshes, so each connected piece faces one way.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace openrac::scene {
struct Vertex;

// Fixes connected triangle winding in place. Closed shells face outward. Open surfaces
// require agreement with authored normals. Ambiguous and non-manifold components stay as-is.
std::size_t repair_mesh_winding(std::span<const Vertex> vertices, std::span<std::uint32_t> indices);
}  // namespace openrac::scene
