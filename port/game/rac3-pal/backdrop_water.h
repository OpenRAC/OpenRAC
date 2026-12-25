// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A menu does not run the level's ocean object. Close the openings below the bridges with
// a stationary surface at its own height, lit by the map's sky and distance fog.

#pragma once

#include <cmath>
#include <cstdint>
#include <utility>

#include "polaris/features/scene/level.h"

namespace openrac::game::rac3 {

// Ocean object 2871 in the multiplayer gameplay files. Height is the float at +0x4c in
// its variables. The tint at +0x30 and the underwater colour at +0x3a guide the deep water.
struct Water {
    int level;            // Which map has this sheet.
    float height;         // Waterline in world units.
    renderer::Vec3 tint;  // Surface colour in display bytes.
};

// Lay down one opaque, vertex-coloured mesh. The gentle variation along the crests keeps the
// near water distinct from the horizon without another texture, overlay or per-frame update.
inline void add_water(scene::LevelData& level, const Water& water) {
    // The online maps fit inside 1024 units. Continue beyond them into the distance fog.
    constexpr int kSide = 129;
    constexpr int kStep = 16;
    constexpr int kStart = -512;
    const auto base = static_cast<std::uint32_t>(level.vertices.size());
    const auto first = static_cast<std::uint32_t>(level.indices.size());

    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            scene::Vertex v{};

            v.position[0] = static_cast<float>(kStart + x * kStep);
            v.position[1] = static_cast<float>(kStart + y * kStep);
            v.position[2] = water.height;
            v.normal[2] = 1;
            v.light_slot = -1;
            // Two crossing ripples, with no more than one tenth variation in brightness.
            const float wave = 1 + 0.06f * std::sin(v.position[0] * 0.03f + v.position[1] * 0.18f)
                               + 0.04f * std::cos(v.position[0] * 0.08f - v.position[1] * 0.12f);

            for (std::size_t i = 0; i < water.tint.size(); ++i) {
                v.colour[i] = water.tint[i] * wave / 255;
            }

            v.colour[3] = 1;
            level.vertices.push_back(v);

            // Each vertex after the top and left edges completes one rectangle.
            if (x > 0 && y > 0) {
                const auto n = base + static_cast<std::uint32_t>(y * kSide + x);

                level.indices.insert(
                    level.indices.end(), {n - kSide - 1, n - kSide, n, n - kSide - 1, n, n - 1}
                );
            }
        }
    }

    const auto count = static_cast<std::uint32_t>(level.indices.size()) - first;
    const int material = static_cast<int>(level.materials.size());

    level.materials.emplace_back();
    scene::Model model;

    model.name = "Water";
    model.min = {kStart, kStart, water.height};
    constexpr int kEnd = kStart + (kSide - 1) * kStep;

    model.max = {kEnd, kEnd, water.height};
    model.primitives.push_back({first, count, material});
    const auto index = static_cast<std::uint32_t>(level.models.size());

    level.models.push_back(std::move(model));
    level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].push_back({.model = index});
}

// The other four maps have no ocean object. A match always draws the game's own water.
inline void prepare_backdrop(scene::LevelData& level) {
    constexpr Water kWater[] = {
        {40, 190, {49, 72, 63}},
        {41, 61.35f, {42, 74, 109}},
        {42, 92, {65, 56, 75}},
        {43, 92, {138, 86, 48}},
        {45, 76.527f, {15, 29, 45}},
        {47, 76.527f, {18, 26, 36}},
    };

    for (const auto& water : kWater) {
        // One sheet per map, regardless of the number of islands.
        if (water.level == level.level) {
            add_water(level, water);
            return;
        }
    }
}

}  // namespace openrac::game::rac3
