// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// CameraWalls: triangles bucketed in 4-unit cells; a segment walks the cells it crosses in order
// (a 3D grid walk) and tests their triangles from both sides.

#include "polaris/features/scene/camera_walls.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace openrac::scene {

namespace {

// The cells walked at most: a segment longer than this many cells is cut (a camera's never is).
constexpr int kMostCells = 4096;

// Returns the index of the cell of edge `size` that holds coordinate `v`, rounding down.
int cell_of(float v, float size) {
    return static_cast<int>(std::floor(v / size));
}

// Returns the axis whose next cell boundary `next` comes first; a tie goes to the later axis.
std::size_t first_axis(const std::array<float, 3>& next) {
    // X against Y first, then the nearer of them against Z.
    if (next[0] < next[1]) {
        return next[0] < next[2] ? 0 : 2;
    }

    return next[1] < next[2] ? 1 : 2;
}

}  // namespace

CameraWalls::CameraWalls(std::vector<Triangle> triangles) : m_triangles(std::move(triangles)) {
    // File each triangle under every cell its bounding box covers.
    for (std::uint32_t i = 0; i < m_triangles.size(); ++i) {
        file_triangle(i);
    }
}

void CameraWalls::file_triangle(std::uint32_t index) {
    const Triangle& t = m_triangles[index];
    std::array<int, 3> low{};
    std::array<int, 3> high{};

    // The box's lowest and highest cell on each axis.
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float lo = std::min({t[0][axis], t[1][axis], t[2][axis]});
        const float hi = std::max({t[0][axis], t[1][axis], t[2][axis]});

        low[axis] = cell_of(lo, kCell);
        high[axis] = cell_of(hi, kCell);
    }

    // A huge triangle (a bad export) is left out rather than filling the grid.
    if ((high[0] - low[0] + 1) * (high[1] - low[1] + 1) * (high[2] - low[2] + 1) > 4096) {
        return;
    }

    // Every layer of cells the box spans.
    for (int z = low[2]; z <= high[2]; ++z) {
        // Every row of cells in that layer.
        for (int y = low[1]; y <= high[1]; ++y) {
            // Every cell in that row.
            for (int x = low[0]; x <= high[0]; ++x) {
                m_cells[key(x, y, z)].push_back(index);
            }
        }
    }
}

std::int64_t CameraWalls::key(int x, int y, int z) {
    constexpr std::int64_t kSpan = 1 << 21;

    const auto part = [](int v) {
        return static_cast<std::int64_t>(v) & (kSpan - 1);
    };

    return part(x) | part(y) << 21 | part(z) << 42;
}

float CameraWalls::hit(
    const std::vector<std::uint32_t>& cell, const Vec3& a, const Vec3& d, float best
) const {
    // Test the segment's line against each triangle (Moller-Trumbore), keeping the nearest hit.
    for (const std::uint32_t index : cell) {
        const Triangle& t = m_triangles[index];
        const Vec3 e1{t[1][0] - t[0][0], t[1][1] - t[0][1], t[1][2] - t[0][2]};
        const Vec3 e2{t[2][0] - t[0][0], t[2][1] - t[0][1], t[2][2] - t[0][2]};
        const Vec3 p = renderer::cross(d, e2);
        const float det = renderer::dot(e1, p);

        // A line parallel to the face's plane never meets it.
        if (std::abs(det) < 1e-12f) {
            continue;
        }

        const float inv = 1.0f / det;
        const Vec3 s{a[0] - t[0][0], a[1] - t[0][1], a[2] - t[0][2]};
        const float u = renderer::dot(s, p) * inv;

        // The line meets the plane outside the face, past its first edge.
        if (u < 0 || u > 1) {
            continue;
        }

        const Vec3 q = renderer::cross(s, e1);
        const float v = renderer::dot(d, q) * inv;

        // The line meets the plane outside the face, past its other edges.
        if (v < 0 || u + v > 1) {
            continue;
        }

        const float along = renderer::dot(e2, q) * inv;

        // Only a hit ahead of `a` and nearer than the best so far counts.
        if (along >= 0 && along < best) {
            best = along;
        }
    }

    return best;
}

float CameraWalls::clear(const Vec3& a, const Vec3& b) const {
    const Vec3 d{b[0] - a[0], b[1] - a[1], b[2] - a[2]};

    // No walls, or a segment of no length (or not a number), has nothing in the way.
    if (m_cells.empty() || !(renderer::dot(d, d) > 0)) {
        return 1;
    }

    std::array<int, 3> cell{};
    std::array<int, 3> step{};
    std::array<float, 3> next{};    // t of the next cell boundary on each axis
    std::array<float, 3> across{};  // t to cross one whole cell on each axis
    constexpr float kNever = std::numeric_limits<float>::infinity();

    // Set up the grid walk on each axis: the start cell, the step's sign and the t of the
    // boundaries.
    for (std::size_t axis = 0; axis < 3; ++axis) {
        cell[axis] = cell_of(a[axis], kCell);

        // The step follows the segment's direction; an axis it does not move along is never
        // crossed.
        if (d[axis] > 0) {
            step[axis] = 1;
            next[axis] = ((static_cast<float>(cell[axis]) + 1) * kCell - a[axis]) / d[axis];
            across[axis] = kCell / d[axis];
        } else if (d[axis] < 0) {
            step[axis] = -1;
            next[axis] = (static_cast<float>(cell[axis]) * kCell - a[axis]) / d[axis];
            across[axis] = -kCell / d[axis];
        } else {
            next[axis] = across[axis] = kNever;
        }
    }

    float best = 1;

    // Walk the cells the segment crosses in order; the loop stops at a hit or the segment's end.
    for (int walked = 0; walked < kMostCells; ++walked) {
        // Test the triangles of this cell, if any are filed under it.
        if (const auto found = m_cells.find(key(cell[0], cell[1], cell[2]));
            found != m_cells.end()) {
            best = hit(found->second, a, d, best);
        }

        const std::size_t axis = first_axis(next);

        // A hit inside this cell is nearer than anything past it; the end is in this cell.
        if (best <= next[axis] || next[axis] > 1) {
            break;
        }

        cell[axis] += step[axis];
        next[axis] += across[axis];
    }

    return std::clamp(best, 0.0f, 1.0f);
}

}  // namespace openrac::scene
