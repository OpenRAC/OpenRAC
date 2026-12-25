// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Compares the production depth sampler and atlas upload against independently filtered scalar codes.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>

#include "enhanced_viewer_shaders.h"
#include "polaris/core/framebuffer.h"
#include "polaris/enhanced/lighting/probe_compression_tile.h"
#include "polaris/enhanced/lighting/probe_depth.h"
#include "polaris/enhanced/lighting/probe_texture_encode.h"
#include "polaris/enhanced/viewer/probe_lighting.h"
#include "tests/check.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

namespace {
using namespace openrac;
using namespace gl;
constexpr unsigned kSide =
    16;  // Includes exact octahedral edges and interior interpolation samples.

// Fullscreen triangle needs no source vertex attributes.
constexpr const char* kDepthVertex = R"(#version 410 core
void main() {
    vec2 p = vec2(float((gl_VertexID<<1)&2), float(gl_VertexID&2));
    gl_Position = vec4(p*2.-1., 0, 1);
})";

// Encodes the sampler result as float bits for independent CPU comparison.
constexpr const char* kDepthFragment = R"(
uniform int sample_probe;
uniform int fixture_check;
layout(location=0) out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec2 uv = vec2(pixel.x / 2, pixel.y) / 15.;
    vec3 direction = vec3(uv*2.-1., 0);
    direction.z = 1.-abs(direction.x)-abs(direction.y);
    if (direction.z < 0.) {
        direction.xy = (1.-abs(direction.yx)) * mix(vec2(-1),vec2(1),greaterThanEqual(direction.xy,vec2(0)));
    }
    ivec2 tile = ivec2(sample_probe % probe_tiles_x, sample_probe / probe_tiles_x);
    vec2 moments = probe_depth_sample(tile, direction);
    vec3 ranges = texelFetch(probe_depth_ranges, tile, 0).xyz;
    vec2 world = vec2(ranges.x + ranges.z * moments.x, ranges.z * ranges.z * moments.y);
    bool sparse = pixel.x % 2 != 0;
    float value = world[pixel.x % 2];
    if (fixture_check == 1) {
        value = probe_visibility_weight(0.0, moments, ranges.xy, sparse);
    } else if (fixture_check == 2) {
        // Compare normalized visibility to the previous world-space evaluation using
        // the same hardware-filtered moments, including the constant-depth tiles.
        float distance = world.x + max(.01, .5 * sqrt(world.y));
        float difference = distance - world.x;
        float variance = world.y * (sparse ? .5 : 1.0);
        float denominator = variance + difference * difference;
        float reference = variance / max(denominator, 1e-30);
        reference = reference * reference * reference;
        value = abs(probe_visibility_weight(distance, moments, ranges.xy, sparse) - reference);
        if (ranges.z == 0.0) {
            value = max(value, abs(1.0 - probe_visibility_weight(world.x, moments, ranges.xy, sparse)));
        }
    }
    uint bits = floatBitsToUint(value);
    result = vec4(bits & 255u, (bits>>8)&255u, (bits>>16)&255u, bits>>24)/255.;
})";

// Owns fixture objects until all reads have completed or setup has failed.
struct Fixture {
    unsigned vao = 0;  // Fullscreen triangle has no vertex buffer.
    renderer::FrameBuffer frame;
    renderer::Shader shader;
    lighting::ProbeLighting probes;

    Fixture() = default;
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    // Releases the VAO while the hidden Vulkan context still exists.
    ~Fixture() { glDeleteVertexArrays(1, &vao); }
};

// Builds open, shallow low-spread and ordinary mixed fields without exceeding the ray cap.
lighting::Float2 source_moments(std::size_t probe, unsigned x, unsigned y, float cap) {
    // The first tile is an exact open field.
    if (probe == 0) {
        return {cap, cap * cap};
    }

    float mean = 2.f + static_cast<float>(x + y + probe % 11);
    float variance = static_cast<float>(x % 3);

    // Tiny shallow spreads share a tile with broad uncertainty, reproducing RG8 outliers.
    if (probe == 1) {
        mean = x <= 3 ? .033f + .0001f * static_cast<float>(x + y) : 16.f;
        variance = x <= 3 ? .008f * .008f : 15.f * 15.f;
    }

    return {mean, mean * mean + variance};
}

// Includes open, constant-depth and mixed-depth tiles to exercise zero ranges and total variance.
lighting::ProbeVolume source_volume() {
    lighting::ProbeGrid grid;

    grid.max_distance = 32;
    grid.dimensions = {5, 4, 8};  // 160 tiles cross both file and widened runtime row boundaries.
    auto volume = lighting::ProbeVolume::allocate(grid);

    // Fill each probe.
    for (std::size_t p = 0; p < volume.probes.size(); ++p) {
        volume.probes[p].valid = true;

        // Each row.
        for (unsigned y = 1; y <= 6; ++y) {
            // Each texel.
            for (unsigned x = 1; x <= 6; ++x) {
                const auto at = p * 64 + static_cast<std::size_t>(y) * 8 + x;

                volume.distance_moments[at] = source_moments(p, x, y, grid.max_distance);
                volume.irradiance[at] = {1, 1, 1};
            }
        }
    }

    lighting::update_probe_gutters(volume);

    return volume;
}

// The reference reconstructs local means before summing within- and between-texel variance.
lighting::Float2 reference(
    const lighting::ProbeVolume& volume,
    const std::vector<lighting::Float2>& codes,
    std::size_t probe,
    lighting::Float2 uv
) {
    // Match the fragment's single octahedral decode/encode before selecting neighbours.
    uv = lighting::oct_encode(lighting::oct_decode(uv));
    const float px = .5f + uv[0] * 6, py = .5f + uv[1] * 6;
    const unsigned x = static_cast<unsigned>(px), y = static_cast<unsigned>(py);
    const float u = px - static_cast<float>(x), v = py - static_cast<float>(y);
    const std::array<float, 4> weights{(1 - u) * (1 - v), u * (1 - v), (1 - u) * v, u * v};
    std::array<lighting::Float2, 4> samples{};
    float mean = 0;

    // Read each sample.
    for (unsigned i = 0; i < samples.size(); ++i) {
        const unsigned p = lighting::compression::gutter_source((y + i / 2) * 8 + x + i % 2);

        const auto at =
            (probe / lighting::kProbeAtlasTilesX * 8 + p / 8) * lighting::kProbeAtlasTilesX * 8
            + probe % lighting::kProbeAtlasTilesX * 8 + p % 8;
        samples[i] = codes[at];
        mean += weights[i] * samples[i][0];
    }

    const auto ranges = lighting::probe_depth_parameters(volume, probe);
    float between = 0, within = 0;

    // Sum the variance.
    for (unsigned i = 0; i < samples.size(); ++i) {
        const float delta = samples[i][0] - mean;

        between += weights[i] * delta * delta;
        const float world_mean = ranges[0] + ranges[1] * samples[i][0];
        const float spread = ranges[2] * samples[i][1];

        within += weights[i]
                  * std::min(spread * spread, std::max(0.f, world_mean * (ranges[3] - world_mean)));
    }

    return {ranges[0] + ranges[1] * mean, ranges[1] * ranges[1] * between + within};
}

// Recovers an exact float from four little-endian render-target bytes without alignment assumptions.
float read_float(std::span<const std::uint8_t> pixels, std::size_t offset) {
    std::uint32_t bits = 0;

    // Pack each byte.
    for (unsigned byte = 0; byte < sizeof(float); ++byte) {
        bits |= std::uint32_t(pixels[offset + byte]) << (byte * 8);
    }

    return std::bit_cast<float>(bits);
}

// Checks seam and interior directions independently of the shader's filter implementation.
void check_pixels(
    const lighting::ProbeVolume& volume,
    const std::vector<lighting::Float2>& codes,
    unsigned probe,
    std::span<const std::uint8_t> pixels,
    int fixture_check
) {
    // Check each pixel.
    for (unsigned pixel = 0; pixel < kSide * kSide; ++pixel) {
        const unsigned x = pixel % kSide, y = pixel / kSide;

        auto expected = reference(
            volume,
            codes,
            probe,
            {static_cast<float>(x) / (kSide - 1), static_cast<float>(y) / (kSide - 1)}
        );

        const auto offset = pixel * 2 * 4;

        // A receiver before every mean must remain fully visible regardless of variance.
        if (fixture_check == 1) {
            CHECK(read_float(pixels, offset) == 1.f);
            CHECK(read_float(pixels, offset + 4) == 1.f);
            continue;
        }

        if (fixture_check == 2) {
            CHECK(read_float(pixels, offset) <= .0002f);
            CHECK(read_float(pixels, offset + 4) <= .0002f);
            continue;
        }

        // Fixed-function interpolation may round each fractional coordinate to 8 bits.
        const auto ranges = lighting::probe_depth_parameters(volume, probe);
        const float scale = std::max(ranges[1], ranges[2]);
        const float mean = read_float(pixels, offset);
        const float variance = read_float(pixels, offset + 4);

        CHECK(std::abs(mean - expected[0]) <= scale / 128 + .0001f);
        CHECK(variance >= 0);
        CHECK(std::abs(variance - expected[1]) <= scale * scale / 64 + .0001f);
    }
}

// Exercises the production upload and hardware filtering against the CPU reference.
void draw_and_check(
    Fixture& fixture,
    const lighting::ProbeVolume& volume,
    const std::vector<lighting::Float2>& codes,
    int fixture_check
) {
    glUniform1i(fixture.shader.uniform("fixture_check"), fixture_check);

    // Draw each probe.
    for (unsigned probe = 0; probe < volume.probes.size(); ++probe) {
        glUniform1i(fixture.shader.uniform("sample_probe"), static_cast<int>(probe));
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        std::vector<std::uint8_t> pixels(std::size_t{kSide} * 2 * kSide * 4);

        glReadPixels(0, 0, kSide * 2, kSide, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        check_pixels(volume, codes, probe, pixels, fixture_check);
    }
}

// Directly invokes the production shader helper for decoded baked depth.
void test_depth_sampler(lighting::ProbeDepthFormat format) {
    const auto source = source_volume();

    const auto encoded =
        lighting::encode_baked_probes(source, lighting::ProbeTextureFormat::R11G11B10, {}, format);
    // Distinct depth tiles must survive concurrent row writes.
    lighting::BakeThreadPool workers(3);

    CHECK(
        encoded
        == lighting::encode_baked_probes(
            source, lighting::ProbeTextureFormat::R11G11B10, {0, &workers}, format
        )
    );
    const auto volume = lighting::decode_gpu_probes(encoded);
    const auto codes = lighting::decode_probe_depth(volume);
    Fixture fixture;
    std::string error;

    CHECK(fixture.probes.upload(volume, error));
    CHECK(error.empty());
    const std::string fragment =
        "#version 410 core\n" + std::string(lighting::shaders::probes_glsl) + kDepthFragment;
    CHECK(fixture.shader.build("probe depth filtering", kDepthVertex, fragment, error));
    CHECK(error.empty());
    CHECK(fixture.frame.create(kSide * 2, kSide, error));
    glGenVertexArrays(1, &fixture.vao);
    glBindVertexArray(fixture.vao);
    glBindFramebuffer(GL_FRAMEBUFFER, fixture.frame.id());
    glViewport(0, 0, kSide * 2, kSide);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    fixture.shader.use();
    fixture.probes.bind(fixture.shader, scene::Layer::Terrain);
    draw_and_check(fixture, volume, codes, 0);
    draw_and_check(fixture, volume, codes, 1);
    draw_and_check(fixture, volume, codes, 2);
    CHECK(glGetError() == GL_NO_ERROR);
}
}  // namespace

// The same local-moment representation is used for every encoded depth format.
int main() {
    // Report any exception.
    try {
        test::GlContext context;
        std::string error;

        // A missing graphics surface skips the fixture rather than failing CPU-only CI.
        if (!context.open(error)) {
            std::printf("SKIP: %s\n", error.c_str());
            return test::kSkip;
        }

        test_depth_sampler(lighting::ProbeDepthFormat::Rg8);
        test_depth_sampler(lighting::ProbeDepthFormat::Rg16);
        test_depth_sampler(lighting::ProbeDepthFormat::Astc4x4);
        return test::result();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "%s\n", failure.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "unknown depth GPU fixture failure\n");
        return 1;
    }
}
