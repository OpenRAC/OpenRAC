// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests scene::loaded_terrain_chunk (polaris/features/scene/terrain_chunk.h): which streamed terrain chunk is drawn.

#include <array>
#include <vector>

#include "polaris/features/scene/terrain_chunk.h"
#include "tests/check.h"

namespace {

using namespace openrac::scene;

// A model of one terrain chunk: `count` fragments in a row from `x`.
Model chunk_model(int chunk, int count, float x) {
    Model model;

    // One primitive a fragment, one unit apart.
    for (int i = 0; i < count; ++i) {
        Primitive p;

        p.terrain_chunk = chunk;
        p.terrain_fragment = i;
        p.terrain_middle = {x + static_cast<float>(i), 0.0f, 0.0f};
        model.primitives.push_back(p);
    }

    return model;
}

// The game's spheres for `count` fragments in a row from `x`, a little off their middles.
std::vector<std::array<float, 4>> spheres(int count, float x) {
    std::vector<std::array<float, 4>> out;

    // One sphere a fragment.
    for (int i = 0; i < count; ++i) {
        out.push_back({x + static_cast<float>(i) + 0.25f, 0.5f, 0.0f, 1.0f});
    }

    return out;
}

}  // namespace

// Runs the checks; the exit code says whether they passed.
int main() {
    // Tyhrranosis: the level's own terrain and the boss's room with as many fragments, and the
    // battlefield with more.
    const std::vector<Model> models{
        chunk_model(0, 3, 0.0f), chunk_model(1, 3, 500.0f), chunk_model(2, 5, 900.0f)
    };

    // The count alone names a chunk of its own size, whatever the spheres.
    CHECK(loaded_terrain_chunk(models, 5, spheres(5, 0.0f)) == 2);
    CHECK(loaded_terrain_chunk(models, 5, {}) == 2);
    CHECK(loaded_terrain_chunk(models, 4, spheres(4, 0.0f)) == -1);

    // Of two with as many, the one where the game's fragments are.
    CHECK(loaded_terrain_chunk(models, 3, spheres(3, 0.0f)) == 0);
    CHECK(loaded_terrain_chunk(models, 3, spheres(3, 500.0f)) == 1);

    // Without spheres the first stands, as before.
    CHECK(loaded_terrain_chunk(models, 3, {}) == 0);

    return openrac::test::result();
}
