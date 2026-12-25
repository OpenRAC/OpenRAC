// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow atlas's redraw groups (polaris/features/scene/shadow_atlas.h): which views each pass redraws, and
// that a pass's clear rectangle never covers a far cascade kept from an earlier frame. The masks
// are view bits as the header gives them: bits 0 to 3 the cascades, bit 4 (16) the hero's view.

#include <algorithm>
#include <array>

#include "polaris/features/scene/shadow_atlas.h"
#include "tests/check.h"

using namespace openrac;

namespace {

// A clear rectangle in atlas texels: its low and high corners, the high ones exclusive.
struct Bounds {
    int low_x = 0;   // Left edge.
    int low_y = 0;   // Bottom edge.
    int high_x = 0;  // One past the right edge.
    int high_y = 0;  // One past the top edge.
};

// Returns the rectangle around every view of `layout` that the mask `views` draws.
Bounds pass_bounds(const scene::ShadowAtlasLayout& layout, unsigned views) {
    Bounds bounds{layout.size, layout.size, 0, 0};

    // Grow the bounding rectangle over every view this pass draws.
    for (unsigned i = 0; i < layout.rects.size(); ++i) {
        // Only the views in this pass count.
        if (views & (1u << i)) {
            const auto& r = layout.rects[i];

            bounds.low_x = std::min(bounds.low_x, r[0]);
            bounds.low_y = std::min(bounds.low_y, r[1]);
            bounds.high_x = std::max(bounds.high_x, r[0] + r[2]);
            bounds.high_y = std::max(bounds.high_y, r[1] + r[3]);
        }
    }

    return bounds;
}

// Checks that `bounds` covers none of the far cascades of `layout` that `kept` keeps.
void check_kept_outside(
    const scene::ShadowAtlasLayout& layout, unsigned kept, const Bounds& bounds
) {
    // Cascades 1 to 3 are the far ones a frame can keep; cascade 0 is always redrawn.
    for (unsigned i = 1; i < 4; ++i) {
        // A cascade this frame redraws may be covered.
        if (!(kept & (1u << i))) {
            continue;
        }

        const auto& r = layout.rects[i];

        // A kept cascade must lie wholly outside this pass's rectangle.
        CHECK(
            bounds.high_x <= r[0] || bounds.low_x >= r[0] + r[2] || bounds.high_y <= r[1]
            || bounds.low_y >= r[1] + r[3]
        );
    }
}

// Test the actual clear rectangles against every possible set of retained far cascades.
void check_clears(renderer::ShadowQuality quality, unsigned kept, bool hero) {
    const auto layout = scene::shadow_atlas_layout(quality);
    unsigned drawn = 0;

    // Each group is one pass; its views are cleared through their bounding rectangle.
    for (const unsigned views : scene::shadow_atlas_redraw_groups(kept, hero)) {
        // An unused group is 0 and draws nothing.
        if (!views) {
            continue;
        }

        CHECK((drawn & views) == 0);
        drawn |= views;
        check_kept_outside(layout, kept, pass_bounds(layout, views));
    }

    CHECK(drawn == ((15u & ~kept) | (hero ? 16u : 0u)));
}

// Checks that separated far cascades redraw in passes of their own and adjacent ones share one.
void test_fixed_groups() {
    // Redrawing cascades 1 and 3 must leave the retained middle cascade untouched.
    constexpr std::array<unsigned, 4> kSeparated{17u, 2u, 8u, 0u};

    CHECK(scene::shadow_atlas_redraw_groups(4u, true) == kSeparated);
    // Adjacent far cascades still share a pass.
    constexpr std::array<unsigned, 4> kAdjacent{17u, 12u, 0u, 0u};

    CHECK(scene::shadow_atlas_redraw_groups(2u, true) == kAdjacent);
}

// Checks that no pass's clear covers a kept cascade, for every quality, kept set and hero view.
void test_clears_of_every_case() {
    // Every quality, every set of kept cascades, including an unchanged near map, with and
    // without the hero.
    for (const auto quality :
         {renderer::ShadowQuality::Low,
          renderer::ShadowQuality::Medium,
          renderer::ShadowQuality::High}) {
        for (unsigned kept = 0; kept < 16; ++kept) {
            // The hero's view is drawn in some frames and not in others.
            for (const bool hero : {false, true}) {
                check_clears(quality, kept, hero);
            }
        }
    }
}

// The exact vertex-deformation key must invalidate the static depth on any camera/LOD change.
void test_far_terrain_membership() {
    scene::FarTerrainCache cache;
    std::array<float, 4> depth{0, 1, 0, 10};
    float scale = 1.f;
    std::uint64_t revision = 1;

    const auto settle = [&] {
        for (unsigned frame = 0; frame < 5; ++frame) {
            CHECK(!cache.update(true, depth, scale, revision));
            CHECK(!cache.included);
        }

        CHECK(cache.update(true, depth, scale, revision));
        CHECK(cache.included);
        CHECK(!cache.update(true, depth, scale, revision));
    };
    CHECK(!cache.update(true, depth, scale, revision));
    settle();
    depth[3] += .01f;
    CHECK(cache.update(true, depth, scale, revision));
    CHECK(!cache.included);
    settle();
    scale = .5f;
    CHECK(cache.update(true, depth, scale, revision));
    CHECK(!cache.included);
    settle();
    ++revision;
    CHECK(cache.update(true, depth, scale, revision));
    CHECK(!cache.included);
    settle();
    CHECK(cache.update(false, depth, scale, revision));
    CHECK(!cache.included);
    CHECK(!cache.update(false, depth, scale, revision));
    settle();
}

}  // namespace

int main() {
    test_far_terrain_membership();
    test_fixed_groups();
    test_clears_of_every_case();

    return test::result();
}
