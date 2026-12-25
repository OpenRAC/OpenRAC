// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which streamed terrain chunk of a level the game has loaded (LevelScene::apply_terrain_occlusion).
// A level's own terrain (chunk 0) and the chunks the game loads in its place are all in the level's
// file; only the one the game's fragment records are is drawn.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <map>
#include <span>

#include "polaris/features/scene/level.h"

namespace openrac::scene {

// Returns how far the fragments of `chunk` in `models` are from the game's `spheres` (x, y, z and
// radius by fragment number): the mean square distance of their middles; the largest float when the
// chunk has none of them.
inline float terrain_chunk_distance(
    std::span<const Model> models, int chunk, std::span<const std::array<float, 4>> spheres
) {
    float sum = 0.0f;
    std::size_t parts = 0;

    // Every primitive of the chunk against its own fragment's sphere.
    for (const Model& model : models) {
        // Only the chunk's terrain counts.
        for (const Primitive& p : model.primitives) {
            const auto fragment = static_cast<std::size_t>(p.terrain_fragment);

            // Another layer's or another chunk's primitive, or one the game has no sphere for.
            if (p.terrain_fragment < 0 || p.terrain_chunk != chunk || fragment >= spheres.size()) {
                continue;
            }

            // The square of the distance, an axis at a time.
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const float d = p.terrain_middle[axis] - spheres[fragment][axis];

                sum += d * d;
            }

            ++parts;
        }
    }

    return parts != 0 ? sum / static_cast<float>(parts) : std::numeric_limits<float>::max();
}

// Returns the chunk of `models` the game's `fragment_count` records are: the one with as many
// fragments, and of several the one nearest to the records' `spheres` (Up Your Arsenal's
// Tyhrranosis: the level's own terrain and the boss's room have 81 each); -1 when none has.
inline int loaded_terrain_chunk(
    std::span<const Model> models,
    std::size_t fragment_count,
    std::span<const std::array<float, 4>> spheres
) {
    std::map<int, std::size_t> fragments;

    // Count the fragments of each chunk, from the largest fragment number seen.
    for (const Model& model : models) {
        // Only terrain primitives carry a fragment number.
        for (const Primitive& p : model.primitives) {
            // A terrain primitive counts towards its chunk.
            if (p.terrain_fragment >= 0) {
                auto& n = fragments[p.terrain_chunk];

                n = std::max(n, static_cast<std::size_t>(p.terrain_fragment) + 1);
            }
        }
    }

    int found = -1;
    float nearest = 0.0f;

    // The chunks with as many fragments as the game's records; the distance only matters, and is
    // only measured, from the second one on.
    for (const auto& [chunk, n] : fragments) {
        // A chunk of another size is not the one loaded.
        if (n != fragment_count) {
            continue;
        }

        // The first match stands until a nearer one.
        if (found < 0) {
            found = chunk;
            continue;
        }

        // The first match's own distance, once it has a rival.
        if (nearest == 0.0f) {
            nearest = terrain_chunk_distance(models, found, spheres);
        }

        const float distance = terrain_chunk_distance(models, chunk, spheres);

        // Nearer to the game's records than the match so far.
        if (distance < nearest) {
            found = chunk;
            nearest = distance;
        }
    }

    return found;
}

}  // namespace openrac::scene
