// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The detail levels of a level's scenery and terrain, and the scenery the game moved (LevelScene).

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "polaris/core/renderer.h"
#include "polaris/features/scene/level.h"

namespace openrac::scene {

// choose_scenery: per layer (the ties, the shrubs) the instances as loaded, their draw
// distances, their bounds' world centres and whether each is drawn now, 1 or 0 (empty while
// the setting is off). A layer whose export has no distances is never chosen; its source is
// kept for the instances the game moves (move_scenery).
struct Scenery {
    std::vector<Instance> source;
    std::vector<float> distances;
    std::vector<renderer::Vec3> centres;
    std::vector<std::uint8_t> drawn;
    std::vector<std::uint32_t> render_models;
};

// move_scenery: per layer, each instance's state (0 as loaded, 1 moved, 2 removed) and its
// matrix now; the instances a layer leaves out for it. `checked`: whether the game's matrices
// were found to be the loaded ones (per layer: -1 not yet, 0 no, 1 yes).
struct MovedScenery {
    std::vector<std::uint8_t> state;
    std::vector<Mat4> matrix;
    // A tie's matrix, light set and point lights when it was last lit again
    // (relight_moved_tie); lit_set 0xFF: its colours as loaded.
    std::vector<Mat4> lit;
    std::vector<std::uint8_t> lit_set;
    std::vector<std::array<float, 32>> lit_points;
    int checked = -1;
};

struct TieLod {
    float distance;
    std::uint32_t model;
};

struct TerrainLodRange {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
};

struct TerrainLodBinding {
    std::uint32_t model = 0;
    std::uint32_t primitive = 0;
    std::array<TerrainLodRange, 3> ranges{};
};

struct TerrainLodFragment {
    renderer::Vec3 centre{};
    float radius = 0;
    float distance = 0;
    std::array<bool, 3> available{true, false, false};
    unsigned selected = 0;
    bool morph = false;
    std::vector<TerrainLodBinding> bindings;
};

}  // namespace openrac::scene
