// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests probe region selection and blending on constant made-up volumes, with expected colours
// worked out in the test.

#include "enhanced/lighting/probe_regions.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "enhanced/lighting/environment_gi.h"
#include "renderer/math.h"
#include "tests/check.h"
using namespace openrac::lighting;

namespace {
// Builds constant, unobstructed irradiance fixtures with analytic RGB expectations.
ProbeVolume constant_region(const ProbeGrid& grid, Float3 colour) {
    auto volume = ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& probe : volume.probes) {
        probe.valid = true;
    }

    std::fill(volume.irradiance.begin(), volume.irradiance.end(), colour);
    // Constant 1024-unit visibility keeps all fixture receivers unobstructed.
    std::fill(
        volume.distance_moments.begin(), volume.distance_moments.end(), Float2{1024, 1048576}
    );

    return volume;
}

// Three equal RGB contributors average to grey; incomplete dense support retains sparse white.
void test_three_region_blend() {
    ProbeGrid grid;

    grid.spacing = {4, 4, 4};
    grid.dimensions = {5, 5, 5};
    const auto coarse = constant_region(ProbeGrid{}, {1, 1, 1});
    const auto red = constant_region(grid, {1, 0, 0});
    const auto green = constant_region(grid, {0, 1, 0});
    auto blue = constant_region(grid, {0, 0, 1});
    std::array<WeightedProbeRegion, 3> regions{{{&red, 1}, {&green, 1}, {&blue, 1}}};
    auto sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1});

    CHECK(sample.has_value());

    // Equal red, green and blue produce one-third irradiance per channel.
    for (unsigned channel = 0; channel < 3; ++channel) {
        CHECK(sample && std::abs(sample->irradiance[channel] - 1.0f / 3.0f) < 0.0001f);
    }

    // Three quarter-strength locals leave one quarter of the sparse white contribution.
    for (auto& region : regions) {
        region.weight = 0.25f;
    }

    sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1});
    CHECK(sample && sample->irradiance == (Float3{0.5f, 0.5f, 0.5f}));

    // Occluded support stays a dark contributor rather than exposing bright sparse lighting.
    for (auto& region : regions) {
        region.weight = 1;
    }

    std::fill(
        blue.distance_moments.begin(), blue.distance_moments.end(), Float2{0.001f, 0.000001f}
    );
    sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1});
    CHECK(sample && sample->irradiance[2] == 0);
    CHECK(sample && std::abs(sample->irradiance[0] - 1.0f / 3.0f) < 0.0001f);
}

// Provenance follows actual blending, including dark valid locals and invalid-grid fallback.
void test_support_provenance() {
    ProbeGrid grid;

    grid.spacing = {4, 4, 4};
    grid.dimensions = {5, 5, 5};
    auto coarse = constant_region(grid, {1, 1, 1});
    auto local = constant_region(grid, {0, 0, 0});
    std::array<WeightedProbeRegion, 1> regions{{{&local, 1}}};
    ProbeRegionSupport support;
    auto sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1}, {}, &support);

    CHECK(sample && sample->irradiance == Float3{});
    CHECK(support.dense == 1 && support.sparse == 0);
    regions[0].weight = .25f;
    sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1}, {}, &support);
    CHECK(sample && sample->irradiance == (Float3{.75f, .75f, .75f}));
    CHECK(support.dense == .25f && support.sparse == .75f);

    // Invalidate the local probes.
    for (auto& probe : local.probes) {
        probe.valid = false;
    }

    sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1}, {}, &support);
    CHECK(sample && support.dense == 0 && support.sparse == 1);

    // Invalidate the coarse probes.
    for (auto& probe : coarse.probes) {
        probe.valid = false;
    }

    sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1}, {}, &support);
    CHECK(!sample && support.dense == 0 && support.sparse == 0);
    // Four overlapping locals trigger support ranking; the fourth valid black field must win.
    std::vector<ProbeVolume> volumes{coarse, local, local, local, constant_region(grid, {})};
    const bake_detail::CaptureGi field(volumes);
    EnvironmentBakeSettings options;

    sample = field.sample_result({8, 8, 8}, {0, 0, 1}, {0, 0, 1}, options, &support);
    CHECK(sample && sample->irradiance == Float3{} && support.dense == 1 && support.sparse == 0);
}
}  // namespace

int main() {
    test_three_region_blend();
    test_support_provenance();
    ProbeGrid grid;

    grid.spacing = {4, 4, 4};
    grid.dimensions = {5, 5, 5};
    std::vector<ProbeGrid> grids(5, grid);

    // Space the grids apart.
    for (unsigned i = 0; i < grids.size(); ++i) {
        grids[i].origin[0] = float(i) * 300;
    }

    CHECK(probe_region_distance(grid, {8, 8, 8}) == 0);
    CHECK(probe_region_distance(grid, {48, 8, 8}) == 32);
    CHECK(std::abs(probe_region_distance(grid, {19, 20, 16}) - 5) < 0.0001f);
    ProbeRegionSelector selector;

    selector.update(grids, {8, 8, 8}, 0.1f);
    CHECK(selector.slots[0].region == 0 && selector.slots[0].weight == 0.2f);
    selector.update(grids, {8, 8, 8}, 1);
    CHECK(selector.slots[0].weight == 1);
    // Teleports retire the old resident gradually before recycling its slot.
    selector.update(grids, {908, 8, 8}, 0.1f);
    CHECK(selector.slots[0].region == 0 && selector.slots[0].weight > 0);
    CHECK(selector.slots[1].region == 3);
    selector.update(grids, {908, 8, 8}, 1);
    CHECK(selector.slots[0].region == -1 && selector.slots[1].region == 3);
    selector.update(grids, {4000, 0, 0}, 0.1f);
    CHECK(selector.slots[1].weight > 0 && selector.slots[1].weight < 1);
    selector.update(grids, {4000, 0, 0}, 1);
    CHECK(selector.slots[0].region == -1 && selector.slots[1].region == -1);
    // Four coincident candidates select three with stable IDs.
    grids.assign(4, grid);
    selector.update(grids, {8, 8, 8}, 1);
    CHECK(
        selector.slots[0].region == 0 && selector.slots[1].region == 1
        && selector.slots[2].region == 2
    );
    selector.update(grids, {8.01f, 8, 8}, 0.1f);
    CHECK(
        selector.slots[0].region == 0 && selector.slots[1].region == 1
        && selector.slots[2].region == 2
    );
    selector.update(grids, {80, 8, 8}, 1);  // 64 units outside the AABB: halfway fade
    CHECK(std::abs(selector.slots[0].weight - 0.5f) < 0.0001f);
    selector.update(grids, {std::numeric_limits<float>::quiet_NaN(), 0, 0}, 1);
    CHECK(selector.slots[0].region == -1 && selector.slots[1].region == -1);

    // Real reversed-depth perspective: partially visible boxes are eligible
    // even when their centres are offscreen; near/far and rear boxes reject.
    const auto projection = openrac::renderer::perspective_reversed(1.570796327f, 1, 1, 1000);

    const auto clip = openrac::renderer::multiply(
        projection, openrac::renderer::look_along({0, 0, 0}, {1, 0, 0}, {0, 0, 1})
    );
    ProbeGrid front = grid, rear = grid, side = grid, edge = grid, far = grid;

    front.origin = {30, -8, -8};
    rear.origin = {-20, -8, -8};
    side.origin = {20, 60, -8};
    edge.origin = {30, 40, -8};
    far.origin = {1200, -8, -8};
    CHECK(probe_region_in_frustum(front, clip));
    CHECK(!probe_region_in_frustum(rear, clip));
    CHECK(!probe_region_in_frustum(side, clip));
    CHECK(probe_region_in_frustum(edge, clip));
    CHECK(!probe_region_in_frustum(far, clip));
    ProbeGrid inside = grid;

    inside.origin = {-8, -8, -8};
    CHECK(probe_region_in_frustum(inside, clip));
    ProbeGrid before_near = grid;

    before_near.origin = {0.1f, -0.1f, -0.1f};
    before_near.spacing = {0.1f, 0.1f, 0.1f};
    CHECK(!probe_region_in_frustum(before_near, clip));
    auto bad_clip = clip;

    bad_clip[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(probe_region_in_frustum(rear, bad_clip));

    ProbeGrid farther_front = front;

    farther_front.origin[0] = 60;
    grids = {rear, side, front, farther_front};
    grids[1].origin = {0, 20, 0};  // Nearby side box is entirely outside the forward frustum.
    selector = {};
    selector.update(grids, {0, 0, 0}, 1);
    CHECK(
        selector.slots[0].region == 0 && selector.slots[1].region == 1
        && selector.slots[2].region == 2
    );
    selector.update(grids, {0, 0, 0}, 0.1f, &clip);
    CHECK(selector.slots[1].region == 1 && selector.slots[1].weight > 0);
    selector.update(grids, {0, 0, 0}, 1, &clip);
    CHECK(
        selector.slots[0].region == 0 && selector.slots[1].region == 3
        && selector.slots[2].region == 2
    );
    CHECK(selector.slots[1].weight > 0 && selector.slots[1].weight < 1);

    const auto turned = openrac::renderer::multiply(
        projection, openrac::renderer::look_along({0, 0, 0}, {-1, 0, 0}, {0, 0, 1})
    );
    selector.update(grids, {0, 0, 0}, 1, &turned);
    // The rear box becomes visible; the two nearest offscreen boxes fill the spare slots.
    CHECK(
        selector.slots[0].region == 0 && selector.slots[1].region == 1
        && selector.slots[2].region == 2
    );
    selector.update(grids, {0, 0, 0}, 0.01f, &turned);
    CHECK(
        selector.slots[0].region == 0 && selector.slots[1].region == 1
        && selector.slots[2].region == 2
    );

    ProbeGrid coarse_grid;
    auto coarse = ProbeVolume::allocate(coarse_grid);
    auto a = ProbeVolume::allocate(grid), b = ProbeVolume::allocate(grid);

    // Set up each volume.
    for (auto* v : {&coarse, &a, &b}) {
        // Mark every probe valid.
        for (auto& p : v->probes) {
            p.valid = true;
        }

        // Set every moment far.
        for (auto& m : v->distance_moments) {
            m = {1024, 1024 * 1024};
        }
    }

    // Coarse probes are red.
    for (auto& e : coarse.irradiance) {
        e = {1, 0, 0};
    }

    // Region A is green.
    for (auto& e : a.irradiance) {
        e = {0, 1, 0};
    }

    // Region B is blue.
    for (auto& e : b.irradiance) {
        e = {0, 0, 1};
    }

    std::array<WeightedProbeRegion, 2> regions{{{&a, 0.25f}, {&b, 0.25f}}};
    auto sample = sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1});

    CHECK(sample && sample->irradiance == (Float3{0.5f, 0.25f, 0.25f}));
    std::swap(regions[0], regions[1]);
    CHECK(
        sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1})->irradiance
        == sample->irradiance
    );
    regions[0].weight = regions[1].weight = 1;
    CHECK(
        sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1})->irradiance
        == (Float3{0, 0.5f, 0.5f})
    );

    // Invalidate region B.
    for (auto& p : b.probes) {
        p.valid = false;
    }

    CHECK(
        sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1})->irradiance == (Float3{0, 1, 0})
    );

    // Set region A's moments near.
    for (auto& m : a.distance_moments) {
        m = {0.001f, 0.000001f};
    }

    CHECK(sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1})->irradiance == Float3{});
    regions[0].weight = regions[1].weight = 0;
    CHECK(
        sample_probe_regions(coarse, regions, {8, 8, 8}, {0, 0, 1})->irradiance == (Float3{1, 0, 0})
    );

    return openrac::test::result();
}
