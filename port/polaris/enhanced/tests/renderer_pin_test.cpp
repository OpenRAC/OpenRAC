// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the CPU side of the enhanced renderer (polaris/enhanced/renderer/), written
// before the refactor that splits its long functions: the material response, the ocean spectrum,
// the impulse contact query and the water mesh's strip and ocean plans. The expected hashes were
// copied from a run of the code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2): they say
// what the code does, not what it should do.
//
// Each test writes what it sees as text and hashes the text. Floats are written with four
// significant digits, so the C library's maths cannot move them; values that only copy bits are
// written as their bits.

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/renderer/material_runtime.h"
#include "polaris/enhanced/renderer/water_impulse_contact.h"
#include "polaris/enhanced/renderer/water_internal.h"
#include "polaris/enhanced/renderer/water_mesh.h"
#include "polaris/enhanced/tests/water_test_bake.h"
#include "tests/check.h"

namespace {
using namespace openrac;

constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;

// The text a test writes, and its hash.
class Log {
public:
    // Adds `value` with four significant digits.
    void add(float value) { m_text += std::format("{:.4g} ", value); }

    // Adds `value` with four significant digits.
    void add(double value) { m_text += std::format("{:.4g} ", value); }

    // Adds `value` as it is.
    void add(std::int64_t value) { m_text += std::format("{} ", value); }

    // Adds `text` as it is.
    void add(std::string_view text) { m_text += std::format("{} ", text); }

    // Adds each value of `values` with four significant digits.
    template <std::size_t N>
    void add(const std::array<float, N>& values) {
        // Each value.
        for (const float value : values) {
            add(value);
        }
    }

    // Returns the FNV-1a hash of the text as 16 hex digits.
    [[nodiscard]] std::string hash() const {
        std::uint64_t hash = kFnvOffset;

        // One byte at a time.
        for (const char c : m_text) {
            hash = (hash ^ static_cast<unsigned char>(c)) * kFnvPrime;
        }

        return std::format("{:016x}", hash);
    }

private:
    std::string m_text;
};

// Prints the hash of `log` under `label` and checks it is `expected`.
void check_hash(const Log& log, std::string_view label, std::string_view expected) {
    const auto hash = log.hash();

    std::printf("%.*s: %s\n", static_cast<int>(label.size()), label.data(), hash.c_str());
    CHECK(hash == expected);
}

// Adds every field of `response`.
void add_response(Log& log, const enhanced::MaterialResponse& response) {
    log.add(std::int64_t{response.original});
    log.add(std::int64_t{response.glass_surface});
    log.add(std::int64_t{response.wet_fur});
    log.add(response.sky_tint);
    log.add(response.reflection.roughness);
    log.add(response.reflection.reflectivity);
    log.add(response.reflection.strength);
    log.add(response.reflection.tint);
    log.add(response.reflection.opacity);
    log.add(response.glass.tint);
    log.add(response.glass.transmission);
    log.add(response.glass.texture_colour);
    log.add(std::int64_t{response.glass.texture_alpha});
    const auto& fur = response.fur;

    log.add(std::int64_t{fur.enabled});
    log.add(std::int64_t{fur.lighting_enabled});
    log.add(std::array{fur.strength, fur.contrast, fur.fade_distance, fur.highlight});
    log.add(std::array{fur.softness, fur.directionality, fur.scattering, fur.environment_strength});
    const auto& wetness = response.wetness;

    log.add(
        std::array{
            wetness.diffuse_scale,
            wetness.specular_strength,
            wetness.dry_roughness,
            wetness.wet_roughness,
            wetness.reflectivity
        }
    );
    log.add(std::int64_t{response.fallback_channels});
    log.add(std::int64_t{response.fur_override});
    log.add(std::int64_t{response.wetness_override});
    log.add(std::int64_t{response.reflection_override});
    log.add(std::int64_t{response.family_override});
    log.add(response.metallic);
    log.add(std::int64_t{response.dielectric_specular});
    log.add(std::int64_t{response.foliage[0]});
    log.add(std::int64_t{response.foliage[1]});
}

// material_response for every kind of property set, on a plain, a metal and the water source.
void test_material_response() {
    const std::vector<materials::Properties> sets{
        {},
        {{"type", std::string("original")}},
        {{"type", std::string("glass-lit")}},
        {{"type", std::string("lit-wet-fur")}, {"fur.strength", .4}},
        {{"type", std::string("lit-fur")}, {"fur.enabled", false}},
        {{"type", std::string("lit")}, {"fur.contrast", .1}},
        {{"shading", std::string("foliage")}},
        {{"shading", std::string("foliage")},
         {"foliage.transmission", .3},
         {"foliage.thickness", .2},
         {"foliage.normal_bend", .6},
         {"surface.roughness", .7}},
        {{"shading", std::string("water")}},
        {{"shading", std::string("glass")}},
        {{"shading", std::string("stylised")}},
        {{"shading", std::string("chrome")}},
        {{"shading", std::string("standard")}, {"surface.roughness", .3}},
        {{"surface.metallic", .5}},
        {{"surface.reflectivity", .1}},
        {{"reflection.strength", 2.}, {"reflection.tint", std::array{.5, .6, .7}}},
        {{"reflection.opacity", .4}},
        {{"surface.diffuse_scale", .5}},
        {{"emission.texture", std::string("glow")}},
        {{"emission.contrast", 2.}, {"surface.diffuse_scale", 1.}},
        {{"emission.vertex_colour", true}},
        {{"wetness.wet_roughness", .2}, {"wetness.reflectivity", .05}},
        {{"wetness.diffuse_scale", .1}, {"wetness.specular_strength", 3.}},
        {{"fur.enabled", false}, {"fur.highlight", .9}},
        {{"glass.transmission", .5},
         {"glass.tint", std::array{.1, .2, .3}},
         {"glass.texture_colour", .3},
         {"glass.texture_alpha", true}},
        {{"surface.tint", std::array{.2, .3, .4}}},
    };
    std::vector<scene::MaterialSource> sources(3);

    sources[0].identity.material_name = "body";
    sources[0].identity.class_id = 7;
    sources[1].identity.material_name = "hull";
    sources[1].identity.class_id = 8;
    sources[1].identity.metal = true;
    sources[2].identity.material_name = "@water";
    Log log;

    // Every set on every source.
    for (const auto& source : sources) {
        // One response each.
        for (const auto& properties : sets) {
            add_response(log, enhanced::material_response(source, properties));
        }
    }

    check_hash(log, "material response", "5af28af00de466fc");
}

// The ocean spectrum's seed and its field at three times, for both bands and an override.
void test_ocean_spectrum() {
    using enhanced::water_detail::OceanSpectrum;
    Log log;

    const auto add_spectrum = [&](OceanSpectrum& spectrum) {
        log.add(spectrum.gain);
        log.add(spectrum.slope_variance);
        log.add(spectrum.tile);

        // Three times.
        for (const double time : {0., 1.25, 7.5}) {
            spectrum.evaluate(time);
            log.add(spectrum.time);

            // Every texel.
            for (const auto& pixel : spectrum.pixels) {
                log.add(pixel);
            }
        }
    };

    add_spectrum(*std::make_unique<OceanSpectrum>(12.));
    add_spectrum(*std::make_unique<OceanSpectrum>(12., true));
    add_spectrum(*std::make_unique<OceanSpectrum>(5., false, 48., .03, 90.));
    check_hash(log, "ocean spectrum", "e9e03d5ebeb79885");
}

// water_impulse_contact for a fan of sweeps over two bodies with dry and wet cells.
void test_water_impulse_contact() {
    // Two bodies of 4 by 4 cells, the second offset and sharing the coast after the first.
    std::array<std::array<float, 4>, 10> bodies{};

    bodies[1][3] = bodies[2][3] = 4;
    bodies[5] = {3, 1, 0, 0};
    bodies[6][3] = bodies[7][3] = 4;
    bodies[8][3] = 16;
    std::array<std::array<float, 4>, 32> coast{};

    // Wet cells at rest heights that rise along the coast; every third cell dry.
    for (std::size_t i = 0; i < coast.size(); ++i) {
        coast[i] = {i % 3 == 0 ? 0.f : 513.f + float(i) * .1f, 1, 0, 0};
    }

    Log log;

    // Sweeps from a ring of points through the bodies.
    for (int from = 0; from < 24; ++from) {
        // Several radii.
        for (const float radius : {.05f, .25f, 1.f}) {
            const int column = from % 6;
            const int row = from / 6;
            const float x = float(column) * .9f - .5f;
            const float y = float(row) * .8f - .3f;

            const renderer::WaterImpulse impulse{
                {x, y, 3}, {4.f - x, 2.f - y, float(from % 4) - 1}, radius, .5f
            };
            const auto hit = enhanced::water_impulse_contact(bodies, coast, impulse);

            log.add(std::int64_t{hit ? hit->body : -1});

            // The point of a hit.
            if (hit) {
                log.add(hit->point);
            }
        }
    }

    renderer::WaterImpulse invalid{};

    invalid.radius = 0;
    log.add(std::int64_t{enhanced::water_impulse_contact(bodies, coast, invalid).has_value()});
    check_hash(log, "impulse contact", "cc33c0e23569e1a9");
}

// Adds an effect mesh, its plan and the coarse sources of the pass.
void add_mesh(Log& log, const enhanced::WaterMesh& mesh, const renderer::EffectMesh& result) {
    log.add(static_cast<std::int64_t>(result.vertices));
    log.add(std::int64_t{result.draws});
    const auto& plan = mesh.plan(result.handle);

    log.add(std::int64_t{plan.first_triangle});
    log.add(std::int64_t{plan.ocean});
    log.add(std::int64_t{plan.coarse});
    log.add(static_cast<std::int64_t>(plan.vertices.size()));

    // Each dense vertex.
    for (const auto& vertex : plan.vertices) {
        log.add(vertex.weights);
        log.add(std::int64_t{vertex.triangle});
    }

    // Each coarse source, by its bits.
    for (const auto& source : mesh.sources()) {
        // Each texel.
        for (const auto& texel : source) {
            // Each word.
            for (const auto word : texel) {
                log.add(std::int64_t{word});
            }
        }
    }

    // The cache counts.
    for (const auto count : mesh.cache_counts()) {
        log.add(std::int64_t{count});
    }
}

// Moves the strip `source` for `frame` of test_water_mesh_strips.
void move_strip(unsigned frame, std::vector<renderer::EffectVertex>& source) {
    // Heights, UVs and colours move every frame.
    for (auto& vertex : source) {
        vertex.z = 1.1f + float(frame % 3) * .9f;
        vertex.s += .13f;
        vertex.rgba ^= 0x10101010u;
    }

    // Frame 4 moves a corner off the grid.
    if (frame == 4) {
        source[1].x += .125f;
    }

    // Frame 6 adds a reversed triangle.
    if (frame == 6) {
        source.insert(source.end(), {source[2], source[1], source[0]});
    }

    // Frame 8 moves the strip away.
    if (frame == 8) {
        // Each vertex.
        for (auto& vertex : source) {
            vertex.x += 100;
        }
    }
}

// The water mesh's strip plans over ten frames of moving strips, with and without reuse.
void test_water_mesh_strips() {
    const test::WaterTestBake data;
    Log log;

    // Without and with reuse.
    for (const bool reuse : {false, true}) {
        renderer::render_opt::set(renderer::render_opt::Opt::WaterMeshReuse, reuse);
        enhanced::WaterMesh mesh(data.folder / "water.bin", data.fingerprint);
        renderer::EffectStrip strip;

        strip.surface = 1;
        std::vector<renderer::EffectVertex> source{
            {0, 0, 1.1f, 0, 0, 0x80808080},
            {1, 0, 1.1f, 1, 0, 0x80808080},
            {0, 1, 1.1f, 0, 1, 0x80808080}
        };

        // Ten frames, each changing the strip.
        for (unsigned frame = 0; frame < 10; ++frame) {
            move_strip(frame, source);
            strip.surface = frame == 5 ? 2 : 1;
            strip.count = static_cast<std::uint32_t>(source.size());
            strip.uv_motion = {{.1f, -.2f}, frame % 2 ? -.03f : .03f, frame * 51u, true};
            mesh.begin_pass();
            add_mesh(log, mesh, mesh.prepare(strip, source));
        }
    }

    renderer::render_opt::reset();
    check_hash(log, "water mesh strips", "b45d043e0e722825");
}

// The ocean grid from the bake's template and from the regular one, for several eyes.
void test_water_mesh_ocean() {
    const test::WaterTestBake data;
    enhanced::WaterMesh baked(data.folder / "water.bin", data.fingerprint);
    enhanced::WaterMesh regular;
    Log log;

    // Both meshes.
    for (auto* mesh : {&baked, &regular}) {
        // Several eyes and ranges.
        for (const auto& [eye, near_radius, horizon] : std::array{
                 std::tuple{renderer::Vec3{0, 0, 10}, 32.f, 4096.f},
                 std::tuple{renderer::Vec3{17.5f, -40.25f, 3}, 24.f, 512.f},
                 std::tuple{renderer::Vec3{-1000, 250, 80}, 8.f, 64.f},
             }) {
            mesh->begin_pass();
            add_mesh(log, *mesh, mesh->prepare_ocean(eye, 2, near_radius, horizon));
        }
    }

    check_hash(log, "water mesh ocean", "e26a4fea4b986ab7");
}
}  // namespace

int main() {
    // Report any exception.
    try {
        test_material_response();
        test_ocean_spectrum();
        test_water_impulse_contact();
        test_water_mesh_strips();
        test_water_mesh_ocean();
        return test::result();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
