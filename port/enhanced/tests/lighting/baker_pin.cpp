// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the Embree probe baker (enhanced/lighting/, built with
// OPENRAC_PROBE_BAKER), written before the refactor that splits its long functions: whole probe
// bakes with fixed and adaptive rays, mesh, point and rectangle light sampling, and swimming
// surfaces with the reflection captures placed over them. The synthetic level bakes the baker's
// own tests run do not reach water, so the water steps are pinned here. The expected hashes were
// copied from a run of the code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2): they say
// what the code does, not what it should do.
//
// Results pass through the C library's sin, cos, sqrt and log, so every number is written with
// four significant digits before it is hashed; the hashes then hold on every platform's library.
// Embree's ray kernels differ with the CPU (SSE2 to AVX-512) and move hits in the last bits, which
// can change a floor or a capture, so the test runs with OPENRAC_EMBREE_MAX_ISA=sse2 (set by its
// CMake test) and the hashes were taken with Embree's SSE2 kernels, which every x86-64 CPU has.

#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "enhanced/lighting/bake.h"
#include "enhanced/lighting/bake_transport.h"
#include "enhanced/lighting/environment_bake.h"
#include "enhanced/lighting/environment_placement.h"
#include "enhanced/tests/probe_bake_fixtures.h"
#include "tests/check.h"

using namespace openrac::lighting;
using namespace openrac::lighting::bake_detail;

namespace {
// Text of the values one pin collects, hashed when it is checked.
class Record {
public:
    // Adds `value` with four significant digits.
    void number(double value) { m_text += std::format("{:.4g} ", value); }

    // Adds each component of `value`.
    void vector(Float3 value) {
        // Each axis.
        for (const float component : value) {
            number(component);
        }
    }

    // Adds a count, index or flag exactly.
    void whole(std::uint64_t value) { m_text += std::format("{} ", value); }

    // Ends one row of the record.
    void row() { m_text += '\n'; }

    // Checks the FNV-1a hash of the record against `expected`; prints the hash on a mismatch.
    void check(std::string_view name, std::string_view expected) const {
        std::uint64_t hash = 0xCBF29CE484222325ull;

        // One character at a time.
        for (const char c : m_text) {
            hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001B3ull;
        }

        const std::string got = std::format("{:016x}", hash);

        // A mismatch is a failure that names the hash the code gave.
        if (got != expected) {
            std::fprintf(
                stderr, "pin %.*s differs: %s\n", int(name.size()), name.data(), got.c_str()
            );
            ++openrac::test::failures();
        }
    }

private:
    std::string m_text;  // Collected values.
};

// Adds the two triangles of quad `a b c d` to `scene` with grey diffuse.
void add_quad(BakeScene& scene, Float3 a, Float3 b, Float3 c, Float3 d) {
    BakeTriangle triangle;

    triangle.diffuse = {.6f, .55f, .5f};
    triangle.vertices = {a, b, c};
    scene.triangles.push_back(triangle);
    triangle.vertices = {a, c, d};
    scene.triangles.push_back(triangle);
}

// A grey room lit by a textured ceiling panel, a point light, a rectangle and a sun.
BakeScene lit_room() {
    BakeScene scene;

    scene.triangles = bake_test::box({-4, -4, 0}, {4, 4, 4});

    // Grey walls bounce light.
    for (auto& triangle : scene.triangles) {
        triangle.diffuse = {.5f, .45f, .4f};
    }

    scene.textures.push_back(
        {2, 2, {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255}}
    );
    BakeTriangle panel;

    panel.vertices = {{{-1, -1, 3.9f}, {1, -1, 3.9f}, {1, 1, 3.9f}}};
    panel.uv = {{{0, 0}, {1, 0}, {1, 1}}};
    panel.emission = {3, 2.5f, 2};
    panel.emission_texture = 0;
    scene.triangles.push_back(panel);
    panel.vertices = {{{2, 2, .1f}, {3, 2, .1f}, {2, 3, .1f}}};
    panel.emission = {0, 1, 4};
    panel.emission_texture = -1;
    scene.triangles.push_back(panel);
    scene.point_emitters.push_back({{-3, 2, 2}, {4, 3, 2}});
    scene.area_emitters.push_back({{3.9f, 0, 2}, {0, 0, .5f}, {0, .5f, 0}, {1, 1, 1}});
    scene.suns.push_back({{.3f, .2f, -.9f}, {.5f, .5f, .4f}, true});
    scene.environment = {.05f, .06f, .08f};

    return scene;
}

// Adds every probe, texel and moment of `volume` to `record`.
void record_volume(Record& record, const ProbeVolume& volume) {
    // Each probe's relocation.
    for (const auto& probe : volume.probes) {
        record.vector(probe.offset);
        record.whole(probe.valid);
        record.whole(probe.relocated);
        record.row();
    }

    // Each irradiance texel.
    for (const auto& texel : volume.irradiance) {
        record.vector(texel);
    }

    record.row();

    // Each distance moment.
    for (const auto& moments : volume.distance_moments) {
        record.number(moments[0]);
        record.number(moments[1]);
    }
}

// Whole bakes of the lit room with fixed rays, with adaptive rays and with no bounce.
void bakes() {
    const BakeScene scene = lit_room();
    ProbeGrid grid;

    grid.origin = {-3, -3, 1};
    grid.spacing = {3, 3, 2};
    grid.dimensions = {3, 3, 2};
    grid.map_resolution = 6;
    const std::array<std::pair<const char*, const char*>, 3> expected{{
        {"bake fixed", "7cc5138cf1f9b038"},
        {"bake adaptive", "c0632c3d378d9130"},
        {"bake direct", "725cb962a9595c4b"},
    }};

    // Each setting.
    for (unsigned variant = 0; variant < expected.size(); ++variant) {
        BakeSettings settings;

        settings.rays_per_probe = 64;
        settings.adaptive_rays = variant == 1;
        settings.bounces = variant == 2 ? 0 : 2;
        settings.seed = 7;
        const ProbeBaker baker(scene, settings, 2);
        Record record;

        record_volume(record, baker.bake(grid, {}, 2));
        record.check(expected[variant].first, expected[variant].second);
    }
}

// Light selection and samples from four points, with and without the nearby-light distribution.
void emitters() {
    const BakeScene input = lit_room();
    const Scene scene(input, {}, {.prepare_nearby_mesh_lights = true});

    const std::array<Float3, 4> origins{
        {{0, 0, 2}, {2.5f, 2.5f, .5f}, {-3, 2, 1.5f}, {3.5f, -3, 3}}
    };
    Record record;

    // Each origin.
    for (const auto& origin : origins) {
        const ProbeLightDistribution distribution(scene, origin);

        record.whole(distribution.local());

        // Every emitter's probability.
        for (std::size_t i = 0; i < scene.emitters.size(); ++i) {
            record.number(distribution.probability(i));
        }

        record.row();
        Random random{12'345};

        // Samples with and without the distribution.
        for (unsigned i = 0; i < 24; ++i) {
            const auto sample =
                sample_emitter(scene, origin, .002f, random, {}, i % 2 ? &distribution : nullptr);

            record.vector(sample.direction);
            record.vector(sample.radiance_weight);
            record.number(sample.pdf);
            record.whole(sample.delta);
            record.row();
        }
    }

    record.check("emitters", "93b042fe96a3654c");
}

// A bank at z 0 beside a pool of `depth`, its surface at z 0 and a step inside it.
std::vector<GameplayTriangle> pool(BakeScene& scene, float depth) {
    add_quad(scene, {-6, -2, 0}, {0, -2, 0}, {0, 10, 0}, {-6, 10, 0});
    add_quad(scene, {0, 0, -depth}, {10, 0, -depth}, {10, 8, -depth}, {0, 8, -depth});
    add_quad(scene, {6, 2, -.4f}, {9, 2, -.4f}, {9, 6, -.4f}, {6, 6, -.4f});
    add_quad(scene, {0, 0, -depth}, {0, 8, -depth}, {0, 8, 0}, {0, 0, 0});
    std::vector<GameplayTriangle> triangles;

    triangles.reserve(scene.triangles.size() + 2);

    // The solid geometry.
    for (const auto& triangle : scene.triangles) {
        triangles.push_back({triangle.vertices, false});
    }

    triangles.push_back({{Float3{0, 0, 0}, Float3{10, 0, 0}, Float3{10, 8, 0}}, true});
    triangles.push_back({{Float3{0, 0, 0}, Float3{10, 8, 0}, Float3{0, 8, 0}}, true});

    return triangles;
}

// Adds every field of each floor sample to `record`.
void record_floors(Record& record, const std::vector<EnvironmentFloorSample>& floors) {
    // Each sample.
    for (const auto& floor : floors) {
        record.vector(floor.position);
        record.whole(floor.region);
        record.number(floor.sky);
        record.whole(floor.anchor);
        record.whole(floor.neighbours.size());

        // Each link.
        for (const unsigned neighbour : floor.neighbours) {
            record.whole(neighbour);
        }

        record.number(floor.water_height.value_or(-999));
        record.number(floor.water_bottom.value_or(-999));
        record.whole(floor.swimming_surface);
        record.whole(floor.underwater);
        record.whole(floor.evidence);
        record.row();
    }
}

// A black GI field, every probe valid and far from walls, so placement sees only geometry.
ProbeVolume black_gi() {
    ProbeGrid grid;

    grid.origin = {-16, -16, -16};
    grid.spacing = {64, 64, 64};
    auto gi = ProbeVolume::allocate(grid);

    // Every probe is valid.
    for (auto& probe : gi.probes) {
        probe.valid = true;
    }

    // Far moments.
    for (auto& moments : gi.distance_moments) {
        moments = {100, 10'000};
    }

    return gi;
}

// Adds the reflection captures placed over `floors` and their report's counts to `record`.
void record_captures(
    Record& record, const Scene& scene, const std::vector<EnvironmentFloorSample>& floors
) {
    const auto gi = black_gi();
    EnvironmentPlacementReport report;

    const auto probes = place_environment_probes(scene, std::span(&gi, 1), floors, {}, {}, &report);

    // Each capture.
    for (const auto& probe : probes) {
        record.vector(probe.position);
        record.vector(probe.minimum);
        record.vector(probe.maximum);
        record.vector(probe.projection_minimum);
        record.vector(probe.projection_maximum);
        record.row();
    }

    record.whole(report.uncovered.size());
    record.whole(report.submerged_captures.size());
    record.whole(report.receivers.size());
}

// Swimming surfaces over deep and shallow pools, with a wet mask, then the captures over them.
void water() {
    const std::array<std::pair<float, float>, 3> cases{{{4, 1}, {.8f, 1}, {4, .5f}}};

    const std::array<const char*, 3> expected{
        {"6cdb3af6167df069", "2fd5be7b5257941d", "8b0c4e4bc0623e75"}
    };

    // Each pool depth and swim depth.
    for (unsigned i = 0; i < cases.size(); ++i) {
        BakeScene source;
        const auto triangles = pool(source, cases[i].first);
        EnvironmentFloorSample bank;

        bank.position = {-2, 4, 0};
        bank.anchor = true;
        bank.lighting_labels = std::vector<unsigned>{0};
        std::vector<EnvironmentFloorSample> floors{bank};

        const auto wet = [](Float3 p) {
            return p[0] < 8.5f;
        };

        append_swimming_surfaces(triangles, floors, 2, i == 2 ? wet : nullptr, cases[i].second);
        Record record;

        record_floors(record, floors);
        record_captures(record, Scene(source), floors);
        record.check(std::format("water {}", i), expected[i]);
    }
}
}  // namespace

// Runs every pin; an exception from the baker fails the test.
int main() {
    // Report any exception.
    try {
        bakes();
        emitters();
        water();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "baker pin: %s\n", error.what());
        return 1;
    }

    return openrac::test::result();
}
