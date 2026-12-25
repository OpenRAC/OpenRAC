// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Captures consume the completed GI field and visible emission, with deterministic parallel output.

#include <cfenv>
#include <cmath>
#include <numbers>
#include <stdexcept>

#include "polaris/enhanced/lighting/environment_bake.h"
#include "polaris/enhanced/lighting/spatial_placement.h"
#include "tests/check.h"

using namespace openrac::lighting;

int main() {
    ProbeGrid grid;

    grid.origin = {-8, -8, 0};
    grid.spacing = {16, 16, 16};
    grid.max_distance = 100;
    auto volume = ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& probe : volume.probes) {
        probe.valid = true;
    }

    // Fill the irradiance.
    for (auto& pixel : volume.irradiance) {
        pixel =
            {2 * std::numbers::pi_v<float>,
             2 * std::numbers::pi_v<float>,
             2 * std::numbers::pi_v<float>};
    }

    // Set every moment far.
    for (auto& moment : volume.distance_moments) {
        moment = {100, 10'000};
    }

    BakeScene scene;

    scene.environment = {0, 0, 0};
    BakeTriangle floor;

    floor.vertices = {Float3{-20, -20, 0}, Float3{20, -20, 0}, Float3{20, 20, 0}};
    floor.diffuse = {.5f, .25f, .1f};
    floor.emission = {100, 100, 100};
    floor.visible_emission = {.125f, 0, 0};
    scene.triangles.push_back(floor);
    floor.vertices = {Float3{-20, -20, 0}, Float3{20, 20, 0}, Float3{-20, 20, 0}};
    scene.triangles.push_back(floor);
    const std::array<EnvironmentFloorSample, 2> seeds{
        {{{0, 0, 0}, 0, 0, true, {}}, {{3, 0, 0}, 1, 0, true, {}}}
    };
    EnvironmentBakeSettings options;

    options.resolution = 8;
    options.maximum_probes = 2;
    options.filter_samples = 16;
    auto global_options = options;

    global_options.global_probe.emplace();
    EnvironmentPlacementReport global_report;

    const auto global =
        bake_environment(scene, {}, std::span(&volume, 1), {}, global_options, {1}, &global_report);
    CHECK(global.probes.size() == 1 && global.influences.size() == 1);
    CHECK(global_report.global_capture == 0);
    CHECK((global.probes.at(0).position == Float3{0, 0, 8}));
    CHECK((global.influences.at(0).minimum == Float3{-22, -22, -2}));
    CHECK((global.influences.at(0).maximum == Float3{22, 22, 18}));
    global_options.global_probe->origin = Float3{-30, 0, 10};
    const auto moved_global =
        bake_environment(scene, {}, std::span(&volume, 1), {}, global_options, {1});
    CHECK(moved_global.probes.at(0).position == *global_options.global_probe->origin);
    CHECK(moved_global.influences.at(0).minimum == global.influences.at(0).minimum);
    CHECK(moved_global.influences.at(0).maximum == global.influences.at(0).maximum);
    CHECK(moved_global.probes.at(0).projection_minimum[0] < -30);
    const auto first = bake_environment(scene, {}, std::span(&volume, 1), seeds, options, {1});
    const auto parallel = bake_environment(scene, {}, std::span(&volume, 1), seeds, options, {2});

    // Disconnected watershed islands retain their captures even within the spacing radius.
    CHECK(first.probes.size() == 2);

    auto spatial = bake_detail::build_spatial_placement(
        scene, seeds, {}, {.reflection_box_distance = options.box_distance}
    );
    const auto watershed_only = bake_detail::build_spatial_placement(scene, seeds, {}, {});

    CHECK(watershed_only.field.cells.size() == spatial.field.cells.size());
    CHECK(watershed_only.reflection.volumes.empty());

    CHECK(first.probes.size() == spatial.field.basins.size());
    CHECK(first.influences.size() == spatial.reflection.volumes.size());

    // Check each influence region.
    for (unsigned i = 0; i < first.influences.size(); ++i) {
        const auto& region = first.influences[i];
        const auto& fitted = spatial.reflection.volumes[i];

        CHECK(region.capture == fitted.basin);
        CHECK(region.frame.axis == fitted.frame.axis);
        CHECK(region.frame.pitch == fitted.frame.pitch);
        const auto minimum = fitted.frame.to_local(fitted.origin);

        // Per axis.
        for (unsigned k = 0; k < 3; ++k) {
            CHECK(std::abs(region.minimum[k] - minimum[k]) < 1e-5f);
            CHECK(std::abs(region.maximum[k] - minimum[k] - fitted.extent[k]) < 1e-5f);
        }
    }

    EnvironmentPlacementReport production_report;

    const auto shared = bake_environment(
        scene, {}, std::span(&volume, 1), seeds, options, {1}, &production_report, nullptr, &spatial
    );
    CHECK(production_report.uncovered.empty());
    CHECK(production_report.watershed.size() == spatial.field.cells.size());
    CHECK(encode_environment(first) == encode_environment(shared));
    // A surface just beyond the sampled space can use its basin's photograph
    // without changing the capture position or box used for parallax.
    const auto& old_region = first.influences.front();

    auto surface = old_region.frame.to_world(
        {old_region.minimum[0] - .25f,
         (old_region.minimum[1] + old_region.maximum[1]) * .5f,
         (old_region.minimum[2] + old_region.maximum[2]) * .5f}
    );
    surface[2] -= .5f;
    spatial.surface_receivers.push_back({surface, {0, 0, 1}, {0, 0, 1}, 0});
    EnvironmentPlacementReport surface_report;
    std::vector<EnvironmentInfluence> surface_regions;

    const auto surface_captures = bake_detail::place_spatial_environment_probes(
        scene,
        scene,
        std::span(&volume, 1),
        seeds,
        {},
        options,
        spatial,
        surface_report,
        surface_regions
    );
    CHECK(surface_report.visible_surface_receivers == 1);
    CHECK(surface_report.visible_surface_reflection_misses == 0);
    CHECK(surface_captures.front().position == first.probes.front().position);
    CHECK(surface_captures.front().projection_minimum == first.probes.front().projection_minimum);
    CHECK(surface_captures.front().projection_maximum == first.probes.front().projection_maximum);
    CHECK(surface_regions.front().minimum[0] < old_region.minimum[0]);

    // A low ledge blocks the surface ray while the offset lookup point is still visible.
    // Exercise both growth of an existing volume and creation of a local water patch.
    for (const float gap : {.25f, 1.5f}) {
        auto& receiver = spatial.surface_receivers.front();

        receiver.position = old_region.frame.to_world(
            {old_region.minimum[0] - gap,
             (old_region.minimum[1] + old_region.maximum[1]) * .5f,
             (old_region.minimum[2] + old_region.maximum[2]) * .5f}
        );
        receiver.position[2] -= .5f;
        receiver.water = true;
        const auto clear_captures = bake_detail::place_spatial_environment_probes(
            scene,
            scene,
            std::span(&volume, 1),
            seeds,
            {},
            options,
            spatial,
            surface_report,
            surface_regions
        );
        CHECK(clear_captures.front().position == first.probes.front().position);
        CHECK(surface_report.visible_surface_reflection_misses == 0);
        CHECK(surface_regions.size() == first.influences.size() + (gap > 1.f));

        const auto camera = first.probes.front().position;
        const auto target = receiver.position;

        const Float3 mid{
            (camera[0] + target[0]) * .5f,
            (camera[1] + target[1]) * .5f,
            (camera[2] + target[2]) * .5f,
        };
        const float dx = target[0] - camera[0], dy = target[1] - camera[1];
        const float length = std::hypot(dx, dy);

        CHECK(length > .5f);
        const Float3 left{mid[0] - dy / length, mid[1] + dx / length, mid[2] - .125f};
        const Float3 right{mid[0] + dy / length, mid[1] - dx / length, left[2]};
        const Float3 top_left{left[0], left[1], mid[2] + .125f};
        const Float3 top_right{right[0], right[1], top_left[2]};
        auto blocked = scene;
        BakeTriangle ledge;

        ledge.vertices = {left, right, top_right};
        blocked.triangles.push_back(ledge);
        ledge.vertices = {left, top_right, top_left};
        blocked.triangles.push_back(ledge);
        const auto blocked_captures = bake_detail::place_spatial_environment_probes(
            blocked,
            scene,
            std::span(&volume, 1),
            seeds,
            {},
            options,
            spatial,
            surface_report,
            surface_regions
        );
        CHECK(blocked_captures.front().position == camera);
        CHECK(surface_report.visible_surface_reflection_misses == 1);
        CHECK(surface_regions.size() == first.influences.size());
        CHECK(surface_regions.front().minimum == old_region.minimum);
    }

    spatial.surface_receivers.clear();
    // A visible-mesh seam can obstruct every sampled camera while collision
    // still permits a bounded subcell relocation; it must not create more regions.
    auto seam_scene = scene;
    BakeTriangle seam;

    seam.vertices = {Float3{.1f, -1, 0}, Float3{.1f, 1, 0}, Float3{.1f, 1, 20}};
    seam_scene.triangles.push_back(seam);
    seam.vertices = {Float3{.1f, -1, 0}, Float3{.1f, 1, 20}, Float3{.1f, -1, 20}};
    seam_scene.triangles.push_back(seam);
    EnvironmentPlacementReport seam_report;
    std::vector<EnvironmentInfluence> seam_regions;

    const auto moved = bake_detail::place_spatial_environment_probes(
        seam_scene,
        scene,
        std::span(&volume, 1),
        seeds,
        {},
        options,
        spatial,
        seam_report,
        seam_regions
    );
    CHECK(moved.size() == first.probes.size() && seam_regions.size() == first.influences.size());
    CHECK(std::abs(moved[0].position[0]) == .5f);
    CHECK(seam_report.uncovered.empty());

    // Check each basin's capture.
    for (unsigned basin = 0; basin < first.probes.size(); ++basin) {
        bool on_cell = false;

        // It sits on one of its cells.
        for (const auto& cell : spatial.field.cells) {
            on_cell |= cell.basin == basin && cell.position == first.probes[basin].position;
        }

        CHECK(on_cell);
    }

    CHECK(encode_environment(first) == encode_environment(parallel));
    BakeThreadPool pool(2);

    // Reused GI workers may retain directed rounding; captures must restore the caller's mode.
    CHECK(pool.run(2, [] { std::fesetround(FE_DOWNWARD); }).has_value());
    const auto reused =
        bake_environment(scene, {}, std::span(&volume, 1), seeds, options, {2, &pool});
    CHECK(encode_environment(first) == encode_environment(reused));
    const unsigned side = first.face_resolution() + 2;
    const unsigned centre = first.face_resolution() / 2 + 1;

    const auto value = unpack_environment_colour(
        first.pixels[std::size_t(centre) * first.width() + 5 * side + centre]
    );
    CHECK(std::abs(value[0] - 1.125f) < .04f);
    CHECK(std::abs(value[1] - .5f) < .02f);
    CHECK(std::abs(value[2] - .2f) < .01f);

    // A capture budget below the basin count fails instead of dropping a playable basin.
    options.maximum_probes = 1;
    bool rejected = false;

    // Record whether the bake is rejected.
    try {
        (void)bake_environment(scene, {}, std::span(&volume, 1), seeds, options, {1});
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    CHECK(rejected);

    return openrac::test::result();
}
