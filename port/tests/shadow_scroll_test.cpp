// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The scrolling shadow window (polaris/features/scene/shadow_scroll.h) and the shadow atlas layout
// (polaris/features/scene/shadow_atlas.h): a scroll redraws each newly exposed texel once, in the cell its world
// coordinate wraps to; small moves keep the cache, scene and sun changes refresh it; the regions'
// matrices land where the culling expects. The expected values follow from the wrap arithmetic and
// the atlas's halving per quality step.
#include <array>
#include <cmath>
#include <vector>

#include "polaris/features/scene/shadow_atlas.h"
#include "polaris/features/scene/shadow_scroll.h"
#include "tests/check.h"

namespace {
using namespace openrac::scene;

// The side of the window check_regions scrolls, in texels.
constexpr int kSize = 8;

// How often each texel of the window was updated, row by row.
using Visits = std::array<int, static_cast<std::size_t>(kSize) * kSize>;

// Checks that `r` stays inside the image and maps each logical texel to the cell its world
// coordinate wraps to after a move to `next`, and counts its texels in `visits`.
void visit_region(
    const ShadowScrollRegion& r, const std::array<std::int64_t, 2>& next, Visits& visits
) {
    CHECK(r.physical[0] >= 0 && r.physical[0] + r.physical[2] <= kSize);
    CHECK(r.physical[1] >= 0 && r.physical[1] + r.physical[3] <= kSize);

    // Every texel of the region, row by row.
    for (int texel = 0; texel < r.logical[2] * r.logical[3]; ++texel) {
        const int x = texel % r.logical[2];
        const int y = texel / r.logical[2];
        const int lx = r.logical[0] + x;
        const int ly = r.logical[1] + y;

        ++visits[ly * kSize + lx];
        CHECK(r.physical[0] + x == shadow_wrap(next[0] + lx, kSize));
        CHECK(r.physical[1] + y == shadow_wrap(next[1] + ly, kSize));
    }
}

// Every new texel is updated exactly once, in the physical cell of its world coordinate.
void check_regions(std::array<std::int64_t, 2> old, std::array<std::int64_t, 2> next, bool full) {
    const auto regions = shadow_scroll_regions(old, next, kSize, full);
    Visits visits{};

    // Each region stays inside the image, and maps each logical texel to its wrapped cell.
    for (const auto& r : regions) {
        visit_region(r, next, visits);
    }

    // A texel is visited once when the move exposed it, and never when the old window held it.
    for (int texel = 0; texel < kSize * kSize; ++texel) {
        const int x = texel % kSize;
        const int y = texel / kSize;
        const auto wx = next[0] + x;
        const auto wy = next[1] + y;

        const bool exposed =
            full || wx < old[0] || wx >= old[0] + kSize || wy < old[1] || wy >= old[1] + kSize;
        CHECK(visits[y * kSize + x] == (exposed ? 1 : 0));
    }
}

// Sub-texel changes retain the cache; scene and sun changes refresh it even at the same camera.
void test_invalidation() {
    ShadowScrollGrid grid;
    const auto requested = openrac::renderer::identity();
    const openrac::renderer::Vec3 low{-5, -5, -5};
    const openrac::renderer::Vec3 high{5, 5, 5};
    auto update = grid.update(requested, {0, 0, -1}, low, high, 16, 1, false);

    CHECK(update.full);
    update = grid.update(requested, {0, 0, -1}, low, high, 16, 1, false);
    CHECK(!update.full && update.regions.empty());
    update = grid.update(requested, {0, 0, -1}, low, high, 16, 2, false);
    CHECK(update.full);
    update = grid.update(requested, {1, 0, -1}, low, high, 16, 2, false);
    CHECK(update.full);
    update = grid.update(requested, {1, 0, -1}, low, high, 16, 2, true);
    CHECK(update.full);

    // The regions of a full refresh all have finite placements.
    for (const auto& r : update.regions) {
        const auto matrix = shadow_scroll_matrix(update, r, 16);

        CHECK(std::isfinite(matrix[12]) && std::isfinite(matrix[13]));
    }

    auto moved = requested;

    moved[12] = -20;
    update = grid.update(moved, {1, 0, -1}, low, high, 16, 2, false);
    CHECK(update.full);
    moved[0] = .1f;
    update = grid.update(moved, {1, 0, -1}, low, high, 16, 2, false);
    CHECK(update.full);
    update = grid.update(moved, {1, 0, -1}, low, {500, 500, 500}, 16, 2, false);
    CHECK(update.full);
}

// Oscillation across the old half-texel boundary should not repeatedly dirty the cache.
void test_subtexel_jitter() {
    using namespace openrac::renderer;
    ShadowScrollGrid grid;
    auto requested = identity();
    auto update = grid.update(requested, {0, 0, -1}, {-5, -5, -5}, {5, 5, 5}, 512, 1, false);
    const auto origin = update.origin;

    const double scale = std::sqrt(
        update.matrix[0] * update.matrix[0] + update.matrix[4] * update.matrix[4]
        + update.matrix[8] * update.matrix[8]
    );
    const double texel = 2 / (512 * scale);

    // Twelve moves that cross the half-texel mark back and forth, by 0.49 and 0.51 of a texel.
    for (unsigned n = 0; n < 12; ++n) {
        requested[12] = static_cast<float>(-(n % 2 ? .51 : .49) * texel);
        update = grid.update(requested, {0, 0, -1}, {-5, -5, -5}, {5, 5, 5}, 512, 1, false);
        CHECK(update.origin == origin);
        CHECK(update.regions.empty());
    }

    requested[12] = static_cast<float>(-2 * texel);
    update = grid.update(requested, {0, 0, -1}, {-5, -5, -5}, {5, 5, 5}, 512, 1, false);
    CHECK(update.origin != origin);
    CHECK(!update.regions.empty() && !update.full);
}

// Returns the centre of `region` placed back in the world from the axes of the window `update`.
openrac::renderer::Vec3 region_centre(
    const ShadowScrollUpdate& update, const ShadowScrollRegion& region
) {
    openrac::renderer::Vec3 world{};

    // The window's two axes, each scaled back from texels to world units.
    for (unsigned k = 0; k < 2; ++k) {
        const float scale = std::sqrt(
            update.matrix[k] * update.matrix[k] + update.matrix[4 + k] * update.matrix[4 + k]
            + update.matrix[8 + k] * update.matrix[8 + k]
        );
        const float coord = static_cast<float>(update.origin[k])
                            + static_cast<float>(region.logical[k])
                            + static_cast<float>(region.logical[2 + k]) * .5f;

        // The world point gathers this axis's part along each world axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            world[axis] += update.matrix[axis * 4 + k] * coord * 2 / (16 * scale * scale);
        }
    }

    return world;
}

// Checks that rasterisation and cropped culling agree at the centre of `region` of `update`.
void check_region_projection(const ShadowScrollUpdate& update, const ShadowScrollRegion& region) {
    using namespace openrac::renderer;
    const Vec3 world = region_centre(update, region);
    const auto raster = shadow_scroll_matrix(update, region, 16);
    const auto point = transform_point(raster, world);

    const auto clipped = transform_point(shadow_region_clip(raster, region.physical, 16), world);

    // Both screen axes of the region's centre.
    for (unsigned k = 0; k < 2; ++k) {
        const float expected = (2.f * static_cast<float>(region.physical[k])
                                + static_cast<float>(region.physical[2 + k]))
                                   / 16
                               - 1;
        CHECK(std::abs(point[k] - expected) < 1e-5f);
        CHECK(std::abs(clipped[k]) < 1e-5f);
    }
}

// Rasterisation and cropped culling agree at each wrapped region's centre.
void test_projection() {
    using namespace openrac::renderer;
    ShadowScrollGrid grid;
    auto requested = identity();

    requested[12] = -1.25f;
    requested[13] = .75f;
    const auto update = grid.update(requested, {0, 0, -1}, {-5, -5, -5}, {5, 5, 5}, 16, 1, false);

    // Each region's centre, placed back in the world from the window's axes.
    for (const auto& region : update.regions) {
        check_region_projection(update, region);
    }
}

// Checks the scroll regions of every move of up to ten texels each way.
void test_scroll_regions() {
    // Every move of up to ten texels each way, both with and without a full refresh.
    for (int y = -10; y <= 10; ++y) {
        // Each horizontal move at this vertical one.
        for (int x = -10; x <= 10; ++x) {
            check_regions({-3, 6}, {x, y}, false);
            check_regions({-3, 6}, {x, y}, true);
        }
    }
}

// Checks that rectangle `i` halves from `high` to `medium` to `low`; the hero's rectangle (4) has
// its own size, so only its position halves.
void check_rect_halves(
    const ShadowAtlasLayout& high,
    const ShadowAtlasLayout& medium,
    const ShadowAtlasLayout& low,
    unsigned i
) {
    // Each of x, y, width and height.
    for (unsigned j = 0; j < 4; ++j) {
        // The hero's rectangle (4) has its own size, so only its position halves per quality.
        if (i >= 4 && j >= 2) {
            continue;
        }

        CHECK(high.rects[i][j] == medium.rects[i][j] * 2);
        CHECK(medium.rects[i][j] == low.rects[i][j] * 2);
    }
}

// Checks that the atlas halves with each quality step, its rectangles stay inside it, and the
// hero's map keeps its own resolution.
void test_atlas_layout() {
    const auto high = shadow_atlas_layout(openrac::renderer::ShadowQuality::High);
    const auto medium = shadow_atlas_layout(openrac::renderer::ShadowQuality::Medium);
    const auto low = shadow_atlas_layout(openrac::renderer::ShadowQuality::Low);

    CHECK(high.size == 3072 && medium.size == 1536 && low.size == 768);

    // Each of the five rectangles at each quality.
    for (unsigned i = 0; i < high.rects.size(); ++i) {
        check_rect_halves(high, medium, low, i);

        CHECK(low.rects[i][0] + low.rects[i][2] <= low.size);
        CHECK(low.rects[i][1] + low.rects[i][3] <= low.size);
        CHECK(low.rects[i][2] > 0 && low.rects[i][3] > 0);
        CHECK(medium.rects[i][0] + medium.rects[i][2] <= medium.size);
        CHECK(medium.rects[i][1] + medium.rects[i][3] <= medium.size);
    }

    // The hero map has its own resolution: 512, 512 and 256 texels.
    CHECK(high.rects[4][2] == 512 && high.rects[4][3] == 512);
    CHECK(medium.rects[4][2] == 512 && medium.rects[4][3] == 512);
    CHECK(low.rects[4][2] == 256 && low.rects[4][3] == 256);
}

}  // namespace

// Runs the region check over a grid of moves, the atlas layout checks, then the tests.
int main() {
    test_scroll_regions();
    test_atlas_layout();
    test_invalidation();
    test_projection();
    test_subtexel_jitter();

    return openrac::test::result();
}
