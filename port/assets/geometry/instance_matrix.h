// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The class-to-world matrix a tie or shrub instance record carries, and the
// two things the readers do with it: the matrix as the renderer needs it, and
// one class-space point placed in the world.

#pragma once

#include <array>
#include <cstddef>

#include "assets/bytes.h"

namespace openrac::assets::rac1 {

// An instance's class-to-world matrix, column-major (matrix[column][row]), translation in column
// 3. The disc keeps a raw 0.01 (or 0) in [3][3].
using InstanceMatrix = std::array<std::array<f32, 4>, 4>;

// The matrix with [3][3] = 1: the loader leaves 0.01 (or 0) there.
[[nodiscard]] inline InstanceMatrix instance_world_matrix(const InstanceMatrix& matrix) {
    auto m = matrix;

    m[3][3] = 1.0f;
    return m;
}

// A class-space point (world units: already x scale / 1024) in world space.
[[nodiscard]] inline std::array<f32, 3> instance_transform_point(
    const InstanceMatrix& matrix, const std::array<f32, 3>& p
) {
    std::array<f32, 3> out{};

    // Each output row is the dot of the point with a matrix row, plus the translation.
    for (std::size_t r = 0; r < 3; ++r) {
        out[r] = matrix[0][r] * p[0] + matrix[1][r] * p[1] + matrix[2][r] * p[2] + matrix[3][r];
    }

    return out;
}

}  // namespace openrac::assets::rac1
