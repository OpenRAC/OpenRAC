// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How a game lights the world by its eight point lights (the light bank's 0x20-byte records after
// its 16 sets), which the profile names and the level scene and its shaders follow.

#pragma once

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

}  // namespace openrac::scene
