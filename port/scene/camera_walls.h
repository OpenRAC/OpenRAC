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

#include "renderer/math.h"

namespace openrac::scene {

using renderer::Vec3;

class CameraWalls {
public:
    using Triangle = std::array<Vec3, 3>;

    explicit CameraWalls(std::vector<Triangle> triangles);

    // How far along the segment from `a` to `b` the first wall is, 0 to 1 (1: nothing between).
    float clear(const Vec3& a, const Vec3& b) const;

    std::size_t size() const { return m_triangles.size(); }

private:
    static constexpr float kCell = 4.0f;

    static std::int64_t key(int x, int y, int z);
    float hit(
        const std::vector<std::uint32_t>& cell, const Vec3& a, const Vec3& d, float best
    ) const;

    std::vector<Triangle> m_triangles;
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> m_cells;
};

// The walls of a level's collision export (water left out: a camera may dip under it). Null, with
// `error`, when the file cannot be read.
std::shared_ptr<const CameraWalls> load_camera_walls(
    const std::filesystem::path& path, std::string& error
);

}  // namespace openrac::scene
