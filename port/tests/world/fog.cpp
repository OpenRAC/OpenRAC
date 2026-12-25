// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The fog line the level's shaders read, checked against the rules fog.h documents.

#include "polaris/features/world/fog.h"

#include <cmath>

#include "tests/check.h"

namespace {

using namespace openrac::renderer::world;

// The level scene's clamp is the programs': F = max(min(F, near), far), so a near intensity under
// the far one never fogs past the far intensity, and a far intensity of 255 fogs nothing (the
// Electrolyzer puzzles use near 100, far 255).
void scene_fog() {
    const auto level = scene_fog_params(0.0f, 100.0f * kUnits, 255.0f, 102.0f);

    CHECK(level.has_value());

    // The parameters are read only when there are some; the check above fails otherwise.
    if (level) {
        CHECK((*level)[2] == 102.0f && (*level)[3] == 255.0f);
        CHECK(std::fabs((*level)[0] * 50.0f * kUnits + (*level)[1] - 178.5f) < 0.01f);
    }

    CHECK(!scene_fog_params(0.0f, 100.0f * kUnits, 100.0f, 255.0f).has_value());
    CHECK(!scene_fog_params(0.0f, 100.0f * kUnits, 255.0f, 255.0f).has_value());
    CHECK(!scene_fog_params(50.0f, 50.0f, 255.0f, 0.0f).has_value());

    // Near under far, far under 255: the far intensity everywhere.
    const auto inverted = scene_fog_params(0.0f, 100.0f * kUnits, 100.0f, 200.0f);

    CHECK(inverted.has_value());

    // The parameters are read only when there are some; the check above fails otherwise.
    if (inverted) {
        CHECK((*inverted)[2] == 200.0f && (*inverted)[3] == 200.0f);
    }

    // Full fog everywhere stays on.
    const auto full = scene_fog_params(0.0f, 1.0f, 0.0f, 0.0f);

    CHECK(full.has_value() && (*full)[2] == 0.0f && (*full)[3] == 0.0f);
}

}  // namespace

// Runs the check.
int main() {
    scene_fog();

    return openrac::test::result();
}
