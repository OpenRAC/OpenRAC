// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A level's walls and ground for a camera that must not pass through them: the triangles of its
// collision export (collision.glb), in a grid of cells, and a segment test against them. The game
// and its memory are never asked.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "polaris/core/math.h"

namespace openrac::scene {

using renderer::Vec3;

// A level's wall and ground triangles, bucketed in a grid of cubic cells for segment tests.
//
// Immutable once built, so any thread may test against it; load_camera_walls shares it as const.
class CameraWalls {
public:
    // One triangle's three corners, in game units.
    using Triangle = std::array<Vec3, 3>;

    // Takes the triangles and files each into every cell its bounding box touches.
    explicit CameraWalls(std::vector<Triangle> triangles);

    // How far along the segment from `a` to `b` the first wall is, 0 to 1 (1: nothing between).
    float clear(const Vec3& a, const Vec3& b) const;

    // Returns the number of triangles kept, the ones left out of the grid included.
    std::size_t size() const { return m_triangles.size(); }

private:
    // A grid cell's edge, in game units.
    static constexpr float kCell = 4.0f;

    // Packs a cell's coordinates into one map key, 21 bits an axis.
    static std::int64_t key(int x, int y, int z);
    // Files triangle `index` under every cell its bounding box covers; a huge one is left out.
    void file_triangle(std::uint32_t index);
    // Returns the nearest hit nearer than `best` along a + d * t, both sides of each face, among
    // the triangles numbered in `cell`.
    float hit(
        const std::vector<std::uint32_t>& cell, const Vec3& a, const Vec3& d, float best
    ) const;

    // Every triangle given, indexed by the cells.
    std::vector<Triangle> m_triangles;
    // The triangle indices filed under each cell's key; cells with none are absent.
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> m_cells;
};

// The walls of a level's collision export (water left out: a camera may dip under it). Null, with
// `error`, when the file cannot be read.
std::shared_ptr<const CameraWalls> load_camera_walls(
    const std::filesystem::path& path, std::string& error
);

}  // namespace openrac::scene
