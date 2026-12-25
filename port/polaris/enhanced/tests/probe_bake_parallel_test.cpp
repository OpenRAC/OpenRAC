// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests that the probe bake gives the same result with any number of workers.

#include <cfenv>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

#include "polaris/enhanced/lighting/bake.h"
#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/tests/probe_bake_fixtures.h"
#include "tests/check.h"

using namespace openrac::lighting;

namespace {
BakeScene fixture() {
    BakeScene scene;

    scene.environment = {.3f, .2f, .1f};
    scene.suns = {{{.2f, .1f, -1}, {1, 2, 3}}};
    scene.point_emitters = {{{0, 0, 3}, {2, 1, .5f}}};
    // Transparent emitters exercise deterministic source-order reduction across worker budgets.
    scene.area_emitters =
        {{{0, 0, 6}, {5, 0, 0}, {0, -5, 0}, {.4f, .3f, .2f}},
         {{2, 0, 8}, {3, 1, 0}, {0, -3, 0}, {.1f, .2f, .4f}}};
    scene.textures.push_back({2, 1, {64, 128, 192, 255, 192, 128, 64, 0}});
    // Floor, cutout wall, and a thin closed slab that exercises relocation.
    scene.triangles =
        {{{{{-30, -30, 0}, {30, -30, 0}, {30, 30, 0}}}},
         {{{{-30, -30, 0}, {30, 30, 0}, {-30, 30, 0}}}},
         {{{{0, -30, 0}, {0, 30, 0}, {0, 30, 30}}}},
         {{{{0, -30, 0}, {0, 30, 30}, {0, -30, 30}}}}};

    // Texture two triangles.
    for (unsigned i = 2; i < 4; ++i) {
        scene.triangles[i].texture = 0;
        scene.triangles[i].uv = {{{0, 0}, {1, 0}, {1, 1}}};
        scene.triangles[i].emission = {.2f, .1f, .05f};
    }

    const std::array<Float3, 8> corners{
        {{-30, -30, -.2f},
         {30, -30, -.2f},
         {30, 30, -.2f},
         {-30, 30, -.2f},
         {-30, -30, .2f},
         {30, -30, .2f},
         {30, 30, .2f},
         {-30, 30, .2f}}
    };

    // Each face of the box.
    for (auto face : std::array<std::array<unsigned, 4>, 6>{
             {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}}
         }) {
        scene.triangles.push_back({{{corners[face[0]], corners[face[1]], corners[face[2]]}}});
        scene.triangles.push_back({{{corners[face[0]], corners[face[2]], corners[face[3]]}}});
    }

    return scene;
}

// Cached tables must respect resolution and rounding changes across repeated volume bakes.
void test_direction_cache() {
    BakeScene scene;

    scene.sky_width = scene.sky_height = 2;
    scene.sky_radiance = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {.1f, .2f, .3f}};
    BakeSettings settings;

    settings.rays_per_probe = 64;
    settings.bounces = 0;
    ProbeGrid grid;
    const int rounding = std::fegetround();
    BakeThreadPool pool(4);
    ProbeBaker prepared(scene, settings, 4, &pool);

    // Each rounding mode.
    for (const int mode : {FE_TONEAREST, FE_TOWARDZERO, FE_TONEAREST}) {
        CHECK(std::fesetround(mode) == 0);
        bool matches = true;

        // Each resolution.
        for (const unsigned resolution : {3u, 4u, 6u, 3u}) {
            grid.map_resolution = resolution;
            const auto independent = encode_probes(bake_probes(grid, scene, settings, {}, 1));

            matches &= encode_probes(prepared.bake(grid, {}, 4)) == independent;
        }

        CHECK(matches);
        CHECK(std::fegetround() == mode);
    }

    CHECK(std::fesetround(rounding) == 0);
}
}  // namespace

int main(int argc, char** argv) {
    const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--benchmark";
    ProbeGrid grid;

    grid.origin = {-3, -3, 0};
    grid.spacing = {2, 2, 2};
    grid.dimensions =
        benchmark ? std::array<std::uint32_t, 3>{8, 8, 8} : std::array<std::uint32_t, 3>{4, 4, 4};
    grid.max_distance = 12;
    BakeSettings settings;

    settings.rays_per_probe = benchmark ? 1024 : 128;
    const auto scene = fixture();
    const auto start = std::chrono::steady_clock::now();
    const auto serial = bake_probes(grid, scene, settings, {}, 1);

    const auto serial_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const auto encoded = encode_probes(serial);
    const auto caller = std::this_thread::get_id();

    // Each thread count.
    for (unsigned threads : {2u, 4u, 0u}) {
        const auto parallel_start = std::chrono::steady_clock::now();
        std::size_t last = 0, calls = 0;

        const auto parallel = bake_probes(
            grid,
            scene,
            settings,
            [&](std::size_t done, std::size_t total) {
                CHECK(std::this_thread::get_id() == caller);
                CHECK(total == grid.probe_count());
                CHECK(calls == 0 ? done == 0 : done > last);
                CHECK(done <= total);
                last = done;
                ++calls;
            },
            threads
        );
        const auto seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - parallel_start)
                .count();
        CHECK(last == grid.probe_count());
        CHECK(calls >= 2);
        CHECK(parallel.irradiance == serial.irradiance);
        CHECK(parallel.distance_moments == serial.distance_moments);

        // Compare each probe.
        for (std::size_t i = 0; i < serial.probes.size(); ++i) {
            CHECK(parallel.probes[i].valid == serial.probes[i].valid);
            CHECK(parallel.probes[i].offset == serial.probes[i].offset);
        }

        CHECK(encode_probes(parallel) == encoded);

        // Print the benchmark.
        if (benchmark) {
            std::cout << "threads " << threads << " seconds " << seconds << " speedup "
                      << serial_seconds / seconds << '\n';
        }
    }

    // Print the hash in benchmark mode.
    if (benchmark) {
        std::uint64_t hash = 14695981039346656037ull;

        // Hash each byte.
        for (auto byte : encoded) {
            hash = (hash ^ byte) * 1099511628211ull;
        }

        std::cout << "serial_seconds " << serial_seconds << " encoded_hash " << hash << '\n';
    } else {
        test_direction_cache();
        // A worker's schedule must not change a probe's convergence decision or encoded maps.
        auto adaptive = settings;

        adaptive.adaptive_rays = true;
        CHECK(
            encode_probes(bake_probes(grid, scene, adaptive, {}, 4))
            == encode_probes(bake_probes(grid, scene, adaptive, {}, 1))
        );
        // A prepared level must produce the same grids and recover after callback cancellation.
        BakeThreadPool pool(4);
        ProbeBaker prepared(scene, settings, 4, &pool);

        CHECK(encode_probes(prepared.bake(grid, {}, 4)) == encoded);
        // A one-worker request still reports from its controller when borrowing a wider pool.
        auto single_grid = grid;

        single_grid.dimensions = {2, 2, 2};
        const auto single = prepared.bake(
            single_grid,
            [&](std::size_t, std::size_t) { CHECK(std::this_thread::get_id() == caller); },
            1
        );
        CHECK(
            encode_probes(single) == encode_probes(bake_probes(single_grid, scene, settings, {}, 1))
        );
        auto local_grid = grid;

        local_grid.origin = {1, 2, 3};
        local_grid.dimensions = {2, 3, 2};
        CHECK(
            encode_probes(prepared.bake(local_grid, {}, 2))
            == encode_probes(bake_probes(local_grid, scene, settings, {}, 1))
        );
        bool cancelled = false;

        // Cancel the prepared bake.
        try {
            prepared.bake(
                grid,
                [](std::size_t done, std::size_t) {
                    // Cancel after the first probe.
                    if (done > 0) {
                        throw std::runtime_error("prepared callback cancelled");
                    }
                },
                4
            );
        } catch (const std::runtime_error&) {
            cancelled = true;
        }

        CHECK(cancelled);
        CHECK(encode_probes(prepared.bake(grid, {}, 4)) == encoded);
        const int rounding = std::fegetround();

        CHECK(std::fesetround(FE_TOWARDZERO) == 0);
        const auto rounded = bake_probes(grid, scene, settings, {}, 1);
        const auto parallel = bake_probes(grid, scene, settings, {}, 4);
        ProbeBaker rounded_baker(scene, settings);

        CHECK(encode_probes(rounded_baker.bake(grid, {}, 4)) == encode_probes(rounded));
        CHECK(parallel.irradiance == rounded.irradiance);
        CHECK(parallel.distance_moments == rounded.distance_moments);
        CHECK(encode_probes(parallel) == encode_probes(rounded));
        CHECK(std::fegetround() == FE_TOWARDZERO);
        CHECK(std::fesetround(rounding) == 0);

        // Each thread count.
        for (unsigned threads : {1u, 4u}) {
            bool caught = false;

            // Cancel the bake.
            try {
                bake_probes(
                    grid,
                    scene,
                    settings,
                    [](std::size_t done, std::size_t) {
                        // Cancel after the first probe.
                        if (done > 0) {
                            throw std::runtime_error("callback cancelled");
                        }
                    },
                    threads
                );
            } catch (const std::runtime_error& error) {
                caught = std::string_view(error.what()) == "callback cancelled";
            }

            CHECK(caught);
        }

        // A small grid clamps even an explicitly excessive thread request.
        grid.dimensions = {2, 2, 2};
        CHECK(
            encode_probes(bake_probes(grid, scene, settings, {}, 1000))
            == encode_probes(bake_probes(grid, scene, settings, {}, 1))
        );
        // A worker's tracing exception must reach the caller after every join.
        BakeScene layered;

        // Many layers.
        for (unsigned i = 0; i < 4098; ++i) {
            const float z = static_cast<float>(i) + 1;

            layered.triangles.push_back(
                {{{{-1000000, -1000000, z}, {1000000, -1000000, z}, {0, 1000000, z}}}}
            );
        }

        grid.origin = {0, 0, 0};
        grid.dimensions = {2, 2, 2};
        bool caught = false;

        // Too many layers must throw.
        try {
            bake_probes(grid, layered, settings, {}, 4);
        } catch (const std::runtime_error& error) {
            caught = std::string_view(error.what()) == "probe occupancy ray exceeds crossing limit";
        }

        CHECK(caught);
    }

    return openrac::test::result();
}
