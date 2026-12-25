// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Captured scenery transforms, lighting and persistent visibility, independent of rendering.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "game/common/draw_distance_list.h"
#include "game/common/profile.h"
#include "polaris/features/scene/level_renderer.h"

namespace openrac::frontend {

// Owned scenery records and their resolved draw-distance caps.
struct CapturedScenery {
    scene::GameScenery scenery;  // Immutable after capture.
    std::uint32_t tie_cap = 0;   // World units; zero when unavailable.
    float shrub_cap = 0.0f;      // World units; zero when unavailable.
};

// The ties that keep the game's own draw distance at every scale: those whose class is listed.
struct GameDistanceTies {
    std::span<const int> classes;                    // Each tie's class, in the records' order.
    const host::DrawDistanceList* listed = nullptr;  // The listed classes; null for none.
};

// Reads records on the capture thread; `words` names matrix and record-pointer globals from
// the game profile, `counts` matches the loaded ties and shrubs, and `scale` is zero for unlimited.
// `words_level`: the level whose program the words are named in (GameProfile::
// scenery_matrices_level), -1 the executable's; `tie_cap_after`: the ties' cap past the records'
// word (GameProfile::tie_cap_after_records); `game_distance`: the ties `scale` does not reach.
CapturedScenery capture_scenery(
    std::span<const std::uint8_t> ram,
    const std::array<std::uint32_t, 4>& words,
    const host::GameState& state,
    float scale,
    const std::array<std::size_t, 2>& counts,
    int words_level = -1,
    std::uint32_t tie_cap_after = 0x48,
    const GameDistanceTies& game_distance = {}
);

// Marks as far each captured terrain fragment in one of `boxes` of `level` while the camera at
// `eye` (world units) is beyond that box's reach, at every draw distance.
void hide_near_terrain(
    scene::GameScenery& scenery,
    std::span<const host::NearTerrain> boxes,
    int level,
    const std::array<float, 3>& eye
);

}  // namespace openrac::frontend
