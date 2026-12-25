// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How a game lights the world by its eight point lights (the light bank's 0x20-byte records after
// its 16 sets), which the profile names and the level scene and its shaders follow.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace openrac::scene {

// The rules a game's point lights follow. The value is the shader's `point_lit` mode for terrain
// (mesh.vert), so the numbers are fixed.
enum class PointLightRules : std::uint8_t {
    // The point lights light nothing.
    None = 0,
    // Going Commando: MobyProc merges the lights reaching a moby with their directions weighted by
    // each colour's (r + g + b) x 0.332 (0x2A5960); PatchTfragVertexLighting (0x2F08E4) adds
    // colour x (1 - d/r) x max(N.(L - P)/d + 1 - d/r, 0) to the terrain. Ties and shrubs are lit
    // again on the CPU (tie_relight.h).
    ByLuminance = 1,
    // Ratchet & Clank: MobyProc (boot 0x211808) weights the merged directions by each light's
    // 1 - d/r; LightTfrags adds colour x N.(L - P)/d x (1 - d/r), with the light's w as back
    // factor, to the terrain; LightTies and LightShrubs light each instance with one third light
    // merged from the lights reaching its centre (docs/engine/systems/LIGHTING.md).
    ByReach = 2,
};

// The original scenery lighting merges the lights reaching the world-space class centre.
// A group's padded bounds contain those centres, so an entirely disjoint light cannot contribute.
// Keep uncertain or boundary cases for the original shader to evaluate.
inline bool scenery_point_lights_reach_box(
    const std::array<float, 64>& lights,
    const std::array<float, 3>& low,
    const std::array<float, 3>& high
) {
    for (std::size_t i = 0; i < 8; ++i) {
        const float* position = lights.data() + i * 8 + 4;

        if (position[3] <= 0.f) {
            continue;
        }

        if (!std::all_of(position, position + 4, [](float value) {
                return std::isfinite(value);
            })) {
            return true;
        }

        double distance_squared = 0.0;

        for (int axis = 0; axis < 3; ++axis) {
            const double coordinate = position[axis];

            const double distance =
                std::max({0.0, double(low[axis]) - coordinate, coordinate - double(high[axis])});
            distance_squared += distance * distance;
        }

        const double radius = double(position[3]) * 1.00001 + .001;

        if (distance_squared <= radius * radius) {
            return true;
        }
    }

    return false;
}

// If a light intersects a group's bounds, its individual class centres can still be disjoint.
// Bound the shader's float transform conservatively even with fused multiply-accumulates.
inline bool scenery_point_lights_reach_centre(
    const std::array<float, 64>& lights,
    const std::array<float, 3>& centre,
    const float (&matrix)[16]
) {
    std::array<float, 3> low{}, high{};

    for (int axis = 0; axis < 3; ++axis) {
        const double a = double(matrix[axis]) * centre[0];
        const double b = double(matrix[axis + 4]) * centre[1];
        const double c = double(matrix[axis + 8]) * centre[2];
        const double d = matrix[axis + 12];
        const double position = a + b + c + d;
        const double pad = .002 + 1e-6 * (std::abs(a) + std::abs(b) + std::abs(c) + std::abs(d));

        if (!std::isfinite(position) || !std::isfinite(pad)) {
            return true;
        }

        low[axis] = float(position - pad);
        high[axis] = float(position + pad);

        if (!std::isfinite(low[axis]) || !std::isfinite(high[axis])) {
            return true;
        }
    }

    return scenery_point_lights_reach_box(lights, low, high);
}

}  // namespace openrac::scene
