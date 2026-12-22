// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which effects go with the mobys photo mode hides (frontend/photo_hide.cpp).
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "game/common/frontend/photo_hide.h"
#include "tests/check.h"

namespace {
using namespace openrac;

constexpr std::uint32_t kHidden = 0x1000;  // The hidden moby, two units round the origin.
constexpr std::uint32_t kShown = 0x2000;   // A moby that is drawn.

// The hidden set the tests use.
frontend::HiddenMobys hidden() {
    return {{kHidden}, {{0, 0, 0, 2}}, {std::min(kShown, kHidden), std::max(kShown, kHidden)}};
}

// A square quad half as wide as `size` each way round (`x`, 0, 0).
renderer::EffectQuad quad_at(float x, float size) {
    renderer::EffectQuad quad{};

    // Each corner: left or right, below or above.
    for (int i = 0; i < 4; ++i) {
        quad.corner[i][0] = x + ((i & 1) != 0 ? size : -size);
        quad.corner[i][2] = (i & 2) != 0 ? size : -size;
        quad.corner[i][3] = 1;
    }

    return quad;
}

// An effect goes with its maker wherever it is, and stays with a shown one.
void test_makers() {
    renderer::EffectQuad far = quad_at(50, 1);

    CHECK(!frontend::hides_quad(hidden(), far));
    far.owners[1] = kHidden;
    CHECK(frontend::hides_quad(hidden(), far));
    far.owners = {};
    far.parent = kHidden;
    CHECK(frontend::hides_quad(hidden(), far));
    far.parent = 0;
    far.attachment = kHidden;
    CHECK(frontend::hides_quad(hidden(), far));

    renderer::EffectQuad near = quad_at(0, 0.5f);

    near.owners[0] = kShown;
    CHECK(!frontend::hides_quad(hidden(), near));
    // An owner that is no moby says nothing: the place decides.
    near.owners[0] = 1;
    CHECK(frontend::hides_quad(hidden(), near));
}

// An effect without a maker goes only when all of it is on a hidden moby.
void test_place() {
    CHECK(frontend::hides_quad(hidden(), quad_at(0, 0.5f)));
    CHECK(!frontend::hides_quad(hidden(), quad_at(0, 20)));
    CHECK(!frontend::hides_quad(hidden(), quad_at(10, 0.5f)));

    renderer::EffectQuad star = quad_at(0, 0.5f);

    star.sky = true;
    CHECK(!frontend::hides_quad(hidden(), star));
}

// A strip goes with its parent, or when it is all on a hidden moby; a sea stays.
void test_strips() {
    renderer::EffectStrip strip;
    std::vector<renderer::EffectVertex> vertices(3);

    vertices[1].x = 1;
    vertices[2].y = 1;
    CHECK(frontend::hides_strip(hidden(), strip, vertices));
    CHECK(!frontend::hides_strip(hidden(), strip, {}));
    vertices[2].y = 100;
    CHECK(!frontend::hides_strip(hidden(), strip, vertices));
    strip.previous_parent = kHidden;
    CHECK(frontend::hides_strip(hidden(), strip, vertices));
    strip.previous_parent = kShown;
    CHECK(!frontend::hides_strip(hidden(), strip, vertices));

    frontend::collapse_strip(vertices);
    CHECK(vertices[1].x == vertices[0].x && vertices[2].y == vertices[0].y);
}

// A hidden quad has no size left.
void test_collapse() {
    renderer::EffectQuad quad = quad_at(3, 1);

    frontend::collapse_quad(quad);

    // Every corner is the first one.
    for (const auto& corner : quad.corner) {
        CHECK(corner[0] == 2 && corner[2] == -1);
    }
}
}  // namespace

int main() {
    test_makers();
    test_place();
    test_strips();
    test_collapse();

    return test::result();
}
