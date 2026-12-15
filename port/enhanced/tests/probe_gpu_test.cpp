// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the GPU probe sampling and bake against the CPU reference.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>

#include "enhanced/lighting/probes.h"
#include "enhanced/renderer/gtao.h"
#include "enhanced/tests/gpu_probe_fixture.h"
#include "enhanced/tests/material_surface_gpu.h"
#include "enhanced/tests/probe_receiver_normals.h"
#include "enhanced/viewer/probe_lighting.h"
#include "enhanced/viewer/scene_lighting.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/vkgl.h"
#endif
#include "scene/level_renderer.h"
#include "scene/mesh_winding.h"
#include "scene/object_preview.h"
#include "tests/check.h"
#include "tests/gl_trace.h"
#include "tests/graph_fixture.h"
#include "tests/render_test_timing.h"
#include "tests/renderer_gl_context.h"
using namespace openrac;
using namespace openrac::gl;

namespace {
using lighting::Float3;

void rejected_bake_message() {
    const auto folder =
        std::filesystem::temp_directory_path()
        / ("openrac-probe-error-"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(folder / "level_01");
    std::ofstream(folder / "level_01/sparse.orpg", std::ios::binary) << "invalid-probe";
    const auto previous_root = lighting::probe_root();

    lighting::set_probe_root(folder);
    lighting::ProbeLighting probes;
    scene::LevelData level;

    level.dir = folder / "level_01";
    level.level = 1;
    probes.load(level);
    CHECK(!probes.has_data());
    CHECK(!probes.load_error().empty());
    probes.release();
    CHECK(probes.load_error().empty());
    lighting::set_probe_root(previous_root);
    std::filesystem::remove_all(folder);  // Only this fixture's newly created data.
}

renderer::Shader* zero_weight_reference = nullptr;
constexpr const char* vertex = R"glsl(#version 410 core
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";
const std::array<std::array<float, 4>, 8> positions{
    {{8, 8, 8, 1},
     {0, 0, 0, 1},
     {16, 16, 16, 1},
     {-1, 8, 8, 1},
     {4, 9, 3, 1},
     {5, 8, 8, 1},
     {8, 8, 8, 1},
     {16, 16, 15, 1}}
};
const std::array<std::array<float, 4>, 8> normals{
    {{0, 0, 1, 0},
     {0, 0, -1, 0},
     {1, 0, 0, 0},
     {0, 0, 1, 0},
     {-1, -1, -1, 0},
     {1, 2, -1, 0},
     {0, 0, 0, 0},
     {0, 0, 1, 0}}
};

// Model atlas precision separately from the CPU interpolation reference. The
// fifth-root encoding magnifies packed-float rounding when decoded back to E.
lighting::ProbeVolume packed_reference(lighting::ProbeVolume volume) {
    // Encode each texel.
    for (auto& texel : volume.irradiance) {
        // Each channel.
        for (unsigned c = 0; c < 3; ++c) {
            const float encoded = lighting::encode_probe_irradiance(texel[c]);
            int exponent = 0;

            std::frexp(encoded, &exponent);
            const int mantissa_bits = c == 2 ? 5 : 6;
            const float step = std::ldexp(1.0f, std::max(exponent - 1, -14) - mantissa_bits);
            const float rounded = std::nearbyint(encoded / step) * step;

            texel[c] = std::pow(rounded, lighting::kProbeIrradianceGamma);
        }
    }

    return volume;
}

void check(
    lighting::ProbeVolume& volume,
    renderer::Shader& shader,
    renderer::FrameBuffer& frame,
    unsigned vao,
    lighting::ProbeVolume* dense = nullptr,
    bool camera_bias = false,
    bool bias_occluder = false
) {
    lighting::ProbeLighting probes;
    std::string error;

    const auto packed_dense =
        dense ? std::optional{openrac::test::gpu_probes(*dense)} : std::nullopt;
    CHECK(probes.upload(
        openrac::test::gpu_probes(volume), error, packed_dense ? &*packed_dense : nullptr
    ));

    // A probe set that did not start is reported.
    if (!probes.active()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return;
    }

    const auto reference_volume = packed_reference(volume);
    const auto reference_dense = dense ? std::optional{packed_reference(*dense)} : std::nullopt;
    // Runtime orientation takes priority; clearing it restores the level direction.
    const Float3 authored{0, 0, -1};
    const auto original_direction = probes.sunlight_direction(authored);

    probes.runtime_sunlight_direction = Float3{0, -1, 0};
    CHECK(probes.sunlight_direction(authored) == (Float3{0, -1, 0}));
    probes.runtime_sunlight_direction.reset();
    CHECK(probes.sunlight_direction(authored) == original_direction);
    // Reuse the uploaded probes while varying each slider independently.
    const std::array<std::array<float, 2>, 4> biases{
        {{0.5f, 0.5f}, {0.5f, 0.0f}, {0.0f, 0.5f}, {0.5f, 0.5f}}
    };

    // Run each camera bias step.
    for (unsigned step = 0; step < (camera_bias ? biases.size() : 1); ++step) {
        probes.normal_bias = biases[step][0];
        probes.view_bias = biases[step][1];
        glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
        glViewport(0, 0, 8, 1);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        shader.use();
        probes.bind(shader, scene::Layer::Terrain);
        glUniform1i(shader.uniform("camera_biased"), camera_bias ? 1 : 0);
        glUniform3f(shader.uniform("test_camera"), 16, 16, 20);
        glUniform4fv(shader.uniform("positions"), 8, positions[0].data());
        glUniform4fv(shader.uniform("normals"), 8, normals[0].data());
        glBindVertexArray(vao);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = frame.read_rgba();

        // Check the zero-weight reference when given.
        if (zero_weight_reference) {
            auto& reference = *zero_weight_reference;

            reference.use();
            probes.bind(reference, scene::Layer::Terrain);
            glUniform1i(reference.uniform("camera_biased"), camera_bias ? 1 : 0);
            glUniform3f(reference.uniform("test_camera"), 16, 16, 20);
            glUniform4fv(reference.uniform("positions"), 8, positions[0].data());
            glUniform4fv(reference.uniform("normals"), 8, normals[0].data());
            openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
            CHECK(frame.read_rgba() == pixels);
        }

        // Check each sample point.
        for (unsigned i = 0; i < 8; ++i) {
            Float3 p{positions[i][0], positions[i][1], positions[i][2]};
            Float3 n{normals[i][0], normals[i][1], normals[i][2]};
            Float3 view_offset{};

            // Camera bias moves the point toward the camera.
            if (camera_bias) {
                const Float3 delta{16 - p[0], 16 - p[1], 20 - p[2]};

                const float length =
                    std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);

                // Each axis.
                for (unsigned c = 0; c < 3; ++c) {
                    view_offset[c] = probes.view_bias * delta[c] / length;
                }
            }

            const auto expected = lighting::sample_probe_volumes(
                reference_volume,
                reference_dense ? &*reference_dense : nullptr,
                p,
                n,
                camera_bias ? probes.normal_bias : 0.02f,
                view_offset
            );
            CHECK(pixels[i * 4 + 3] == (expected ? 255 : 0));

            // Points with no expected value are skipped.
            if (!expected) {
                continue;
            }

            // Each channel must match.
            for (unsigned c = 0; c < 3; ++c) {
                const float gpu = static_cast<float>(pixels[i * 4 + c]) / 255 * 4;

                CHECK(std::abs(gpu - expected->irradiance[c]) < 0.02f);
            }
        }

        // The occluder case checks the last receiver.
        if (bias_occluder) {
            // The final receiver needs both offsets to clear its nearby occluder.
            if (step == 1 || step == 2) {
                CHECK(pixels[7 * 4] < 10);
            } else {
                CHECK(pixels[7 * 4] > 50);
            }
        }

        CHECK(glGetError() == GL_NO_ERROR);
    }

    probes.release();
}

void coverage_seam(
    lighting::ProbeVolume& coarse,
    lighting::ProbeVolume& dense,
    renderer::Shader& shader,
    renderer::FrameBuffer& frame,
    unsigned vao
) {
    const float xs[] = {6, 6.5f, 7, 7.5f, 7.9f, 7.99f, 8, 8.01f};
    std::array<std::array<float, 4>, 8> points{}, directions{};

    // Eight points along the seam.
    for (unsigned i = 0; i < 8; ++i) {
        points[i] = {xs[i], 7, 7, 1};
        directions[i] = {0, 0, 1, 0};
    }

    // Without and with an occluder.
    for (bool occluded : {false, true}) {
        const auto texels = dense.grid.texels_per_probe();

        // Every fifth probe is usable.
        for (std::size_t i = 0; i < dense.probes.size(); ++i) {
            const bool usable = i % 5 == 1;

            dense.probes[i].valid = usable || occluded;

            // Each texel.
            for (std::size_t t = 0; t < texels; ++t) {
                dense.distance_moments[i * texels + t] =
                    usable ? lighting::Float2{1024, 1048576} : lighting::Float2{0.01f, 0.0001f};
            }
        }

        lighting::ProbeLighting probes;
        std::string error;
        const auto packed_dense = openrac::test::gpu_probes(dense);

        CHECK(probes.upload(openrac::test::gpu_probes(coarse), error, &packed_dense));
        glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
        glViewport(0, 0, 8, 1);
        shader.use();
        probes.bind(shader, scene::Layer::Terrain);
        glUniform1i(shader.uniform("camera_biased"), 0);
        glUniform4fv(shader.uniform("positions"), 8, points[0].data());
        glUniform4fv(shader.uniform("normals"), 8, directions[0].data());
        glBindVertexArray(vao);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = frame.read_rgba();

        // Check each point.
        for (unsigned i = 0; i < 8; ++i) {
            CHECK(pixels[i * 4 + 3] == 255);

            // An occluded seam is dark.
            if (occluded) {
                CHECK(pixels[i * 4] == 0);

                // The third point is lit.
                if (i == 2) {
                    CHECK(pixels[i * 4 + 2] >= 63);
                }
            } else {
                CHECK(std::abs(int(pixels[i * 4]) + int(pixels[i * 4 + 2]) - 64) <= 1);
            }

            // Light fades along the seam.
            if (i > 0) {
                CHECK(pixels[i * 4 + 2] <= pixels[(i - 1) * 4 + 2]);
            }

            const auto cpu =
                lighting::sample_probe_volumes(coarse, &dense, {xs[i], 7, 7}, {0, 0, 1});
            CHECK(cpu && std::abs(pixels[i * 4 + 2] / 255.0f * 4 - cpu->irradiance[2]) < 0.02f);
        }

        // Missing probes reach coarse GI; blocked valid probes reach darkness.
        // CPU/GPU parity alone would also accept the old bright fallback.
        CHECK(pixels[2] >= 63);

        // An open seam keeps the fifth point dark.
        if (!occluded) {
            CHECK(pixels[4 * 4 + 2] <= 1);
        }

        CHECK(pixels[5 * 4 + 2] <= 1);
        CHECK(pixels[6 * 4 + 2] == 0);
        CHECK(glGetError() == GL_NO_ERROR);
        probes.release();
    }
}

void material_path(
    scene::Layer layer,
    int blend,
    bool glow,
    bool indirect = false,
    bool authored_light = false,
    bool authored_material = false,
    bool textured_emission = false,
    bool grey_texel = false,
    bool mixed_texel = false,
    bool authored_tint = false,
    float emission_contrast = 1
) {
    scene::LevelData level;

    level.light_sets.resize(256);
    level.light_sets[6] = -1;
    // Keep the receiver in front of the camera; a coplanar eye makes Fresnel fully grazing.
    const Float3 triangle_positions[] = {{-1, -1, -.5f}, {1, -1, -.5f}, {0, 1, -.5f}};

    // Build the triangle's vertices.
    for (const auto& p : triangle_positions) {
        scene::Vertex vtx{};

        std::copy(p.begin(), p.end(), vtx.position);
        vtx.normal[2] = 1;

        // Mobys get a half-grey colour.
        for (unsigned c = 0; c < 3; ++c) {
            vtx.colour[c] = layer == scene::Layer::Mobys ? 0.5f : 0.0f;
        }

        vtx.colour[3] = 1;

        // An authored tint changes the colour.
        if (authored_tint) {
            vtx.colour[0] = .25f;
            vtx.colour[1] = 1;
            vtx.colour[2] = .5f;
        }

        vtx.light_slot = glow ? -2.0f : -1.0f;

        // Static emission must use the instance light slot rather than the mesh's base colour.
        if (authored_tint && layer != scene::Layer::Mobys) {
            vtx.light_slot = 0;
            vtx.colour[0] = .75f;
            vtx.colour[1] = .25f;
            vtx.colour[2] = 1;
        }

        vtx.uv[0] = grey_texel ? .75f : .25f;
        vtx.uv[1] = .5f;
        level.vertices.push_back(vtx);
    }

    level.indices = {0, 1, 2};
    level.materials.push_back({});

    // Authored emission.
    if (authored_material) {
        level.materials.back().emission = {.25f, .125f, .0625f};
    }

    // An authored tint adds a texture.
    if (authored_tint) {
        level.images.emplace_back(1, 1);
        level.images.back()
            .pixels = {255, 128, 0, 255};  // yellow source, authored green modulation
        level.image_paths.push_back("authored-ooze");
        auto& material = level.materials.back();

        material.image = material.emission_image = 0;
        material.emission = {1, 1, 1};
        material.emission_vertex_colour = true;
        material.diffuse_scale = 0;
    }

    // Textured emission adds an emission texture.
    if (textured_emission) {
        level.images.emplace_back(2, 1);
        level.images.back().pixels = {0, 255, 0, 255, 128, 128, 128, 255};

        // A mixed texel varies the texture.
        if (mixed_texel) {
            level.images.back().pixels = {128, 160, 128, 255, 128, 128, 128, 255};
        }

        level.image_paths.push_back("emission-test");
        level.materials.back().emission_image = 0;
    }

    level.materials.back().emission_contrast = emission_contrast;
    scene::Model model;

    // Material inference uses exported model names; an unnamed mesh denotes the sky.
    model.name = layer == scene::Layer::Mobys    ? "moby_7.glb"
                 : layer == scene::Layer::Ties   ? "tie_7.glb"
                 : layer == scene::Layer::Shrubs ? "shrub_7.glb"
                                                 : "terrain.glb";
    model.primitives.push_back({0, 3, 0});
    level.models.push_back(model);
    {
        // This matrix measures diffuse GI, direct light and emission. Use a neutral Lit
        // material so changing the default optical finish cannot contaminate those signals.
        // The environment GPU tests exercise the production specular response separately.
        const auto catalog = materials::parse_catalog(
            R"({"version":1,"overrides":[
          {"id":"diffuse-receiver","match":{"model":")"
            + model.name
            + R"("},"set":{"type":"lit","surface":{"reflectivity":0},"reflection":{"strength":0}}}]})"
        );
        CHECK(catalog);
        const auto assets = scene::identify_materials(level, *catalog);
        CHECK(assets);
        level.material_bindings = scene::resolve_materials(*assets, *catalog).value();
    }
    scene::Instance instance;

    // The packed slot supplies the same artistic tint as the moby fixture through a different path.
    if (authored_tint && layer != scene::Layer::Mobys) {
        instance.lights = 0;
        level.light_colours = {32u | (128u << 8) | (64u << 16) | (128u << 24)};
    }

    // Mobys have a light.
    if (layer == scene::Layer::Mobys) {
        instance.moby_light = {0, 0, 0, 1};
        instance.moby_ambient = {0, 0, 0, glow ? 256.0f : 0.0f};  // glow RGB = red 255

        // Authored lights or materials change it.
        if (authored_light || authored_material) {
            // An authored light.
            if (authored_light) {
                instance.moby_light[3] = -1;
            }

            instance.moby_ambient = {1, .5f, .25f, 0};
        }

        // An authored tint sets the ambient.
        if (authored_tint) {
            instance.moby_ambient = {1, 1, 1, 0};
        }

        instance.blend = blend;

        // Blend mode 1 is half transparent.
        if (blend == 1) {
            instance.tint[3] = 0.5f;
        }
    }

    level.instances[static_cast<std::size_t>(layer)].push_back(instance);
    renderer::Renderer renderer;
    renderer.set_ambient_occlusion(std::make_unique<renderer::Gtao>());
    scene::LevelScene scene;
    lighting::use_scene_lighting(scene);
    std::string error;
    CHECK(scene.upload(level, renderer.textures(), error));
    scene.set_probe_lighting(true, 1.2f);  // explicit intensity for this fixture
    CHECK(renderer.add(std::make_unique<scene::LayerRenderer>(scene, layer), error));
    CHECK(renderer.init(error));
    renderer::FrameBuffer frame;
    CHECK(frame.create(32, 32, error));
    renderer::FrameInput input;
    input.camera.view = renderer::identity();
    input.camera.projection = renderer::identity();
    input.clear_colour = {0, 0, 0, 1};
    renderer.render(input, {frame.id(), 32, 32});
    auto before = frame.read_rgba();
    const auto at = (16 * 32 + 16) * 4;

    // Without glow or authored light the surface starts dark.
    if (!glow && !authored_light && !authored_material) {
        CHECK(before[at] == 0);
    }

    lighting::ProbeGrid grid;
    grid.origin = {-2, -2, -2};
    grid.spacing = {4, 4, 4};
    auto volume = lighting::ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& p : volume.probes) {
        p.valid = true;
    }

    // Fill the irradiance.
    for (auto& e : volume.irradiance) {
        e = {3.14159265f, 3.14159265f, 3.14159265f};
    }

    CHECK(
        lighting::scene_lighting(scene)->set_probe_volume(openrac::test::gpu_probes(volume), error)
    );

    // Indirect light uses probe view 2.
    if (indirect) {
        scene.set_probe_view(2);
    }

    renderer.render(input, {frame.id(), 32, 32});
    auto after = frame.read_rgba();

    // Untextured terrain uses probe view 0.
    if (layer == scene::Layer::Terrain && !textured_emission) {
        scene.set_probe_view(0);
        renderer.render(input, {frame.id(), 32, 32});
        const auto fallback = frame.read_rgba();

        auto* lighting = scene.level_lighting();
        lighting->set_coverage_view(true);
        CHECK(lighting->coverage_view());
        renderer.render(input, {frame.id(), 32, 32});
        const auto coverage = frame.read_rgba();
        CHECK(coverage[at] < 8 && coverage[at + 1] > 64);
        CHECK(coverage != fallback);

        lighting->set_review_view(0);
        CHECK(lighting->mode() == 0);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == fallback);
        lighting->set_review_view(std::nullopt);
        CHECK(lighting->coverage_view());

        lighting->set_coverage_view(false);
        CHECK(!lighting->coverage_view() && lighting->mode() == 0);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == fallback);

        scene.set_probe_view(4);
        CHECK(lighting->mode() == 1);
        lighting->set_coverage_view(std::nullopt);
        CHECK(lighting->coverage_view());
        scene.set_probe_lighting(false, 1.2f);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == fallback);

        scene.set_probe_view(1);
        scene.set_probe_lighting(true, 1.2f);
    }

    // The authored tint shows in the result.
    if (authored_tint) {
        CHECK(std::abs(int(after[at]) - 64) <= 1 && std::abs(int(after[at + 1]) - 128) <= 1);
        CHECK(after[at + 2] == 0);
        CHECK(after == before);  // preserve the original GS green, not the yellow texture

        // Clear the irradiance.
        for (auto& e : volume.irradiance) {
            e = {};
        }

        CHECK(
            lighting::scene_lighting(scene)
                ->set_probe_volume(openrac::test::gpu_probes(volume), error)
        );

        // Try each multiplier.
        for (float multiplier : {0.f, 5.f}) {
            scene.set_probe_lighting(true, multiplier);
            input.gtao = true;
            renderer.render(input, {frame.id(), 32, 32});
            CHECK(frame.read_rgba() == after);
        }

        return;
    }

    // Authored lights or materials are bright.
    if (authored_light || authored_material) {
        CHECK(before[at] > 100);
        CHECK(after[at + 1] > before[at + 1]);  // diffuse still contributes alongside emission

        // GI exposure cannot dim emission; a black volume isolates that term.
        for (auto& e : volume.irradiance) {
            e = {};
        }

        CHECK(
            lighting::scene_lighting(scene)
                ->set_probe_volume(openrac::test::gpu_probes(volume), error)
        );
        std::vector<std::uint8_t> isolated;

        // Try each multiplier.
        for (float multiplier : {0.0f, 5.0f}) {
            scene.set_probe_lighting(true, multiplier);
            renderer.render(input, {frame.id(), 32, 32});
            const auto pixels = frame.read_rgba();
            CHECK(pixels[at + 1] > 0);

            // With no other lights, encoded scripted emission must preserve the original RGB output.
            if (authored_light) {
                // Each channel stays the same.
                for (unsigned c = 0; c < 3; ++c) {
                    CHECK(std::abs(int(pixels[at + c]) - int(before[at + c])) <= 1);
                }
            }

            // Authored materials emit their radiance.
            if (authored_material) {
                // Coloured and neutral texels emit their full configured linear radiance.
                auto linear = [](float c) {
                    return c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
                };
                float texture_green = 1;

                // The second texel is neutral grey; the mixed texel has a weaker green channel.
                if (grey_texel) {
                    texture_green = linear(128.f / 255);
                } else if (mixed_texel) {
                    texture_green = linear(160.f / 255);
                }

                float luminance = textured_emission ? .7152f : 1.f;

                // A grey texel uses the green channel.
                if (grey_texel) {
                    luminance = texture_green;
                } else if (mixed_texel) {
                    luminance = .7152f * texture_green + .2848f * linear(128.f / 255);
                }

                const float gain =
                    emission_contrast > 1 ? std::pow(luminance / .18f, emission_contrast - 1) : 1.f;
                const float e = .125f * texture_green * gain;
                float display =
                    e <= .0031308f ? e * 12.92f : 1.055f * std::pow(e, 1.f / 2.4f) - .055f;
                CHECK(std::abs(int(pixels[at + 1]) - int(std::round(display * 255))) <= 2);
            }

            // Keep the first isolated capture.
            if (isolated.empty()) {
                isolated = pixels;
            } else {
                CHECK(pixels == isolated);
            }
        }

        CHECK(after[at + 1] > isolated[at + 1]);
        input.gtao = true;
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == isolated);  // AO cannot consume the isolated emission term
        input.gtao = false;
        scene.set_probe_view(2);  // GI-only view excludes directly visible emission
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba()[at] == 0);
        CHECK(glGetError() == GL_NO_ERROR);
        return;
    }

    // Glow is pure red.
    if (glow) {
        CHECK(after[at] > 250 && after[at + 1] < 2 && after[at + 2] < 2);
    } else if (blend == 2) {
        CHECK(after[at] == 0 && after[at + 1] == 0 && after[at + 2] == 0);
    } else if (blend == 1) {
        CHECK(after[at] > 99 && after[at] < 105);
    } else if (layer != scene::Layer::Mobys) {
        CHECK(after[at] > 250 && after[at + 1] > 250 && after[at + 2] > 250);
    } else {
        CHECK(after[at] > 200 && after[at] < 207);
    }

    // Opaque surfaces without glow check the runtime controls.
    if (blend == 0 && !glow) {
        // Runtime controls preserve the loaded volume and restore the exact
        // original result when disabled, including AO routing.
        scene.set_probe_lighting(false, 1.2f);
        CHECK(!scene.probes_active());
        CHECK(scene.ao_lighting() == renderer::AoLighting::Legacy);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == before);
        scene.set_probe_lighting(true, 1.2f);
        CHECK(scene.probes_active());
        CHECK(scene.ao_lighting() == renderer::AoLighting::Indirect);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == after);
        scene.set_probe_lighting(true, 0.0f);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba()[at] == 0);
        scene.set_probe_lighting(true, 0.6f);
        renderer.render(input, {frame.id(), 32, 32});
        const auto dimmed = frame.read_rgba();
        CHECK(dimmed[at] > 0 && dimmed[at] < after[at]);
        scene.set_probe_lighting(true, 1.2f);
    }

    // Opaque mobys without glow check direct light.
    if (layer == scene::Layer::Mobys && blend == 0 && !glow) {
        // Direct light must use each fragment's position, rather than the
        // original per-moby colour merge. With black GI, a white point light
        // halfway through its radius supplies about 0.5 * authored tint 0.5.
        for (auto& e : volume.irradiance) {
            e = {0, 0, 0};
        }

        CHECK(
            lighting::scene_lighting(scene)
                ->set_probe_volume(openrac::test::gpu_probes(volume), error)
        );
        std::array<float, 64> points{};
        points[0] = points[1] = points[2] = 1;
        points[6] = .5f;  // One unit above the receiver, halfway through the light's radius.
        points[7] = 2;
        scene.set_point_lights(points);
        renderer.render(input, {frame.id(), 32, 32});
        const auto direct = frame.read_rgba();
        CHECK(direct[at] > 130 && direct[at] < 145);
        scene.set_probe_lighting(true, 0.0f);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == direct);  // GI multiplier never changes direct light
    }

    CHECK(glGetError() == GL_NO_ERROR);

    // Terrain checks the prepass hook when supported.
    if (layer == scene::Layer::Terrain && !glow && lighting::ProbeSelection::supported()) {
        // Exercise the real prepass hook with AO disabled, then enabled. The
        // resolved depth must select green GI before the colour pass shades it.
        auto local_grid = volume.grid;
        local_grid.spacing = {1, 1, 0.5f};
        local_grid.dimensions = {5, 5, 9};
        auto local = lighting::ProbeVolume::allocate(local_grid);

        // Mark every probe valid.
        for (auto& p : local.probes) {
            p.valid = true;
        }

        // Fill the irradiance.
        for (auto& e : local.irradiance) {
            e = {0, 3.14159265f, 0};
        }

        // Fill the moments.
        for (auto& m : local.distance_moments) {
            m = {1024, 1024 * 1024};
        }

        CHECK(
            lighting::scene_lighting(scene)->set_probe_regions(
                openrac::test::gpu_probes(volume), {openrac::test::gpu_probes(local)}, error
            )
        );
        CHECK(scene.compute_probe_selection());
        scene.update_probe_regions(input.camera, 1);
        input.after_world_depth = [&](renderer::WorldDepth world_depth) {
            scene.select_visible_probe_regions(world_depth, input.camera);
        };

        // Without and with AO.
        for (bool ao : {false, true}) {
            input.gtao = ao;
            renderer.render(input, {frame.id(), 32, 32});
            const auto result = frame.read_rgba();
            CHECK(result[at] == 0 && result[at + 1] > 250 && result[at + 2] == 0);
        }
    }

    // Terrain without glow resets the depth.
    if (layer == scene::Layer::Terrain && !glow) {
        input.after_world_depth = {};
        input.gtao = false;
        scene.set_probe_lighting(true, 1.2f);
        // Going Commando terrain keeps its probe contribution and responds to directional RGB.
        // Neither an authored point light nor the original vertex path should affect it.
        volume.grid.game_version = "rac2-ntsc";
        CHECK(
            lighting::scene_lighting(scene)
                ->set_probe_volume(openrac::test::gpu_probes(volume), error)
        );
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba()[at] > 0);
        scene.set_probe_lighting(true, 0);
        lighting::scene_lighting(scene)->set_sunlight_colour(Float3{0, 0, .4f});
        renderer.render(input, {frame.id(), 32, 32});
        const auto sunlight = frame.read_rgba();
        CHECK(sunlight[at] == 0 && sunlight[at + 1] == 0 && sunlight[at + 2] > 64);

        std::array<float, 64> point{};
        point[1] = 1.f;
        point[6] = 1.f;
        point[7] = 4.f;
        scene.set_point_lights(point);
        scene.set_point_light_rules(scene::PointLightRules::ByLuminance);
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == sunlight);

        volume.grid.game_version = "rac2-pal";
        CHECK(
            lighting::scene_lighting(scene)
                ->set_probe_volume(openrac::test::gpu_probes(volume), error)
        );
        renderer.render(input, {frame.id(), 32, 32});
        CHECK(frame.read_rgba() == sunlight);
    }

    renderer.clear_renderers();
    scene.release();
    frame.release();
}

// Actual blended mesh passes must preserve alpha coverage, ordering and GI outside opaque depth.
void closed_shell_winding() {
    // A tetrahedron with separate vertices on each face, as at mesh material seams.
    constexpr std::array<Float3, 4> points{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    constexpr std::array faces{0, 1, 2, 0, 1, 3, 0, 3, 2, 1, 2, 3};
    std::array<scene::Vertex, 12> vertices{};
    std::array<std::uint32_t, 12> indices{};

    // Copy each face's corners.
    for (unsigned i = 0; i < faces.size(); ++i) {
        std::ranges::copy(points[faces[i]], vertices[i].position);
        indices[i] = i;
    }

    CHECK(scene::repair_mesh_winding(vertices, indices) == 1);
    CHECK((std::array{indices[0], indices[1], indices[2]} == std::array{0u, 2u, 1u}));
    CHECK(scene::repair_mesh_winding(vertices, indices) == 0);

    // Flip each triangle's winding.
    for (unsigned i = 0; i < indices.size(); i += 3) {
        std::swap(indices[i + 1], indices[i + 2]);
    }

    CHECK(scene::repair_mesh_winding(vertices, indices) == 4);
    auto duplicate = std::vector<std::uint32_t>(indices.begin(), indices.end());

    duplicate.insert(duplicate.end(), {0, 1, 2});
    const auto before = duplicate;

    CHECK(scene::repair_mesh_winding(vertices, duplicate) == 0);
    CHECK(duplicate == before);
}

void translucent_region_scene(
    const lighting::ProbeVolume& base, const std::vector<lighting::ProbeVolume>& regions
) {
    scene::LevelData level;

    // The triangle's corners.
    for (const auto& p : {Float3{-1, -1, 0}, Float3{1, -1, 0}, Float3{0, 1, 0}}) {
        scene::Vertex v{};

        std::copy(p.begin(), p.end(), v.position);
        v.normal[2] = 1;
        std::fill(std::begin(v.colour), std::end(v.colour), 1.f);
        v.uv[0] = (p[0] + 1) * .5f;
        v.uv[1] = (p[1] + 1) * .5f;
        v.light_slot = -1;
        level.vertices.push_back(v);
    }

    level.indices = {0, 1, 2};
    level.materials.resize(2);
    level.materials[1].cutout = true;
    level.materials[1].image = 0;
    level.images.emplace_back(2, 2);
    level.image_paths.push_back("translucent-region-fixture");
    level.images.back()
        .pixels = {255, 80, 40, 0, 40, 255, 80, 120, 80, 40, 255, 255, 200, 200, 200, 180};
    level.translucent_images.push_back(true);

    // Two materials.
    for (int material = 0; material < 2; ++material) {
        scene::Model model;

        model.min = {-1, -1, 0};
        model.max = {1, 1, 0};
        model.primitives.push_back({0, 3, material});
        level.models.push_back(model);
    }

    // Two translucent faces in one material run, with the near face stored first.
    const auto shell_vertices = level.vertices;

    // Both faces.
    for (int face = 0; face < 2; ++face) {
        // Each vertex.
        for (auto vtx : shell_vertices) {
            vtx.position[2] = face == 0 ? .5f : 0.f;
            vtx.colour[0] = face == 0 ? 1.f : 0.f;
            vtx.colour[1] = 0.f;
            vtx.colour[2] = face == 0 ? 0.f : 1.f;
            vtx.normal[2] = face == 0 ? 1.f : -1.f;
            level.vertices.push_back(vtx);
        }
    }

    level.indices.insert(level.indices.end(), {3, 4, 5, 6, 8, 7});
    scene::Material shell_material;

    shell_material.cutout = true;
    shell_material.colour[3] = .5f;
    level.materials.push_back(shell_material);
    scene::Model shell;

    shell.min = {-1, -1, 0};
    shell.max = {1, 1, .5f};
    shell.primitives.push_back({3, 6, 2});
    level.models.push_back(shell);
    level.indices.insert(level.indices.end(), {3, 5, 4, 6, 8, 7});
    shell.primitives[0].first_index = 9;
    level.models.push_back(shell);
    level.instances[std::size_t(scene::Layer::Terrain)].push_back({});
    renderer::Renderer renderer;
    scene::LevelScene scene;

    lighting::use_scene_lighting(scene);
    std::string error;

    CHECK(scene.upload(level, renderer.textures(), error));
    CHECK(
        lighting::scene_lighting(scene)->set_probe_regions(
            openrac::test::gpu_probes(base), openrac::test::gpu_regions(regions), error
        )
    );
    CHECK(scene.compute_probe_selection());

    // Add each layer.
    for (const auto layer :
         {scene::Layer::Sky, scene::Layer::Terrain, scene::Layer::Ties, scene::Layer::Mobys}) {
        CHECK(renderer.add(std::make_unique<scene::LayerRenderer>(scene, layer), error));
    }

    CHECK(renderer.init(error));
    renderer::FrameBuffer target;

    CHECK(target.create(35, 19, error));
    renderer::FrameInput input;

    input.camera.projection = renderer::perspective_reversed(1.f, 35.f / 19.f, .1f, 10.f);
    input.volumetric_quality = renderer::VolumetricQuality::Off;
    unsigned selections = 0;

    input.after_world_depth = [&](renderer::WorldDepth world_depth) {
        scene.select_visible_probe_regions(world_depth, input.camera);
        ++selections;
    };

    // Move the camera over four ticks.
    for (unsigned tick = 0; tick < 4; ++tick) {
        input.camera.position = {.1f * float(tick), 0, 2};
        input.camera.view = renderer::look_along(input.camera.position, {0, 0, -1}, {0, 1, 0});
        scene::Instance tie;

        tie.model = 1;
        tie.matrix[12] = .05f * float(tick);
        tie.matrix[14] = .75f;
        scene.set_instances(scene::Layer::Ties, {tie});
        tie.matrix[12] = -.1f;
        tie.matrix[14] = 1.1f;
        tie.tint[3] = .7f;
        scene.set_instances(scene::Layer::Mobys, {tie});
        renderer::render_opt::set(renderer::render_opt::Opt::ProbeTranslucentTiles, false);
        renderer.render(input, {target.id(), 35, 19});
        const auto reference = target.read_rgba();

        CHECK(renderer.last_stats().draw_calls > 0);
        const auto centre = (9 * 35 + 17) * 4;

        CHECK(reference[centre] || reference[centre + 1] || reference[centre + 2]);
        renderer::render_opt::set(renderer::render_opt::Opt::ProbeTranslucentTiles, true);
        renderer.render(input, {target.id(), 35, 19});
        CHECK(target.read_rgba() == reference);
    }

    CHECK(selections == 8);
    scene.set_probe_view(0);
    input.after_world_depth = {};
    input.clear_colour = {0, 0, 0, 1};
    scene.set_instances(scene::Layer::Terrain, {});
    scene.set_instances(scene::Layer::Mobys, {});
    scene::Instance shell_instance;

    shell_instance.model = 2;
    scene.set_instances(scene::Layer::Ties, {shell_instance});
    const unsigned centre = (9 * 35 + 17) * 4;

    renderer.render(input, {target.id(), 35, 19});
    const auto stored_order = target.read_rgba();

    CHECK(stored_order[centre + 2] > stored_order[centre]);
    input.transparent_back_faces_first = true;
    renderer.render(input, {target.id(), 35, 19});
    const auto back_faces_first = target.read_rgba();

    CHECK(back_faces_first[centre] > back_faces_first[centre + 2]);
    CHECK(back_faces_first[centre + 2] > 0);
    input.transparent_back_faces_first = false;
    renderer.render(input, {target.id(), 35, 19});
    CHECK(target.read_rgba() == stored_order);
    shell_instance.model = 3;
    scene.set_instances(scene::Layer::Ties, {shell_instance});
    scene.prepare_transparent_winding(level);
    input.transparent_back_faces_first = true;
    renderer.render(input, {target.id(), 35, 19});
    CHECK(target.read_rgba() == back_faces_first);
    input.transparent_back_faces_first = false;
    renderer.render(input, {target.id(), 35, 19});
    CHECK(target.read_rgba() == stored_order);
    scene.release();
    renderer.release();
    renderer::render_opt::reset();
}

void compute_regions(renderer::Shader&, renderer::FrameBuffer&, unsigned vao) {
    // Skip without tiled probes.
    if (!lighting::ProbeSelection::supported()) {
        std::printf("Tiled probe fixture unavailable on this context\n");
        return;
    }

    lighting::ProbeGrid grid;

    grid.origin = {-4, -4, -4};
    grid.spacing = {4, 4, 4};
    grid.dimensions = {3, 3, 3};
    auto base = lighting::ProbeVolume::allocate(grid);

    const auto fill = [](auto& volume, Float3 colour) {
        // Mark every probe valid.
        for (auto& p : volume.probes) {
            p.valid = true;
        }

        // Fill the irradiance.
        for (auto& e : volume.irradiance) {
            e = colour;
        }

        // Fill the moments.
        for (auto& m : volume.distance_moments) {
            m = {1024, 1024 * 1024};
        }
    };
    fill(base, {1, 0, 0});
    std::vector<lighting::ProbeVolume> regions;

    // Make 35 regions.
    for (int i = 0; i < 35; ++i) {
        auto local = grid;

        local.origin = {i == 0 ? -1.0f : i == 32 ? -0.25f : i == 34 ? 0.5f : 2.0f, -1, -0.5f};

        // Region 31 sits on a separate depth layer.
        if (i == 31) {
            local.origin = {-0.25f, -1, 0.5f};  // separate depth layer
        }

        local.spacing = {0.125f, 0.25f, 0.25f};
        local.dimensions = {7, 9, 5};

        // Region 1 moves left.
        if (i == 1) {
            local.origin[0] = -1;
            local.spacing[0] = 0.25f;
            local.dimensions[0] = 4;
        }

        // Region 2 moves left.
        if (i == 2) {
            local.origin[0] = -1;
            local.spacing[0] = 0.0625f;
            local.dimensions[0] = 13;
        }

        // Region 3 moves left.
        if (i == 3) {
            local.origin[0] = -1;
            local.spacing[0] = 0.03125f;
            local.dimensions[0] = 25;
        }

        auto region = lighting::ProbeVolume::allocate(local);

        fill(
            region,
            i == 0              ? Float3{0, 1, 0}
            : i == 2 || i == 32 ? Float3{0, 0, 1}
            : i == 34           ? Float3{1, 1, 0}
                                : Float3{1, 0, 1}
        );

        // Region 3 is finer.
        if (i == 3) {
            // This finer grid has only one valid corner near the checked overlap pixel.
            for (auto& p : region.probes) {
                p.valid = false;
            }

            const auto nx = local.dimensions[0], ny = local.dimensions[1];

            region.probes[9 + nx * (4 + ny * 3)].valid = true;
        }

        regions.push_back(std::move(region));
    }

    lighting::ProbeLighting probes;
    std::string error;

    CHECK(probes.upload_regions(
        openrac::test::gpu_probes(base), openrac::test::gpu_regions(regions), error
    ));
    CHECK(probes.compute_selection());

    // A failed selection releases the probes.
    if (!probes.compute_selection()) {
        probes.release();
        return;
    }

    std::string fragment = "#version 410 core\n";

    fragment += lighting::shaders::probes_glsl;
    fragment += R"glsl(uniform sampler2D receiver_depth;
uniform mat4 test_clip;
uniform vec2 test_extent;
uniform float receiver_override;
uniform int test_candidates;
layout(location = 0) out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    float d = texelFetch(receiver_depth, pixel, 0).r;
    if (receiver_override >= 0.) d = receiver_override;
    if (d <= 0.0) {
        result = vec4(0, 0, 0, 1);
        return;
    }
    if (test_candidates != 0) {
        int count = int(texelFetch(probe_region_masks, 0).r), candidates = 0;
        for (int slot = 0; slot < count; ++slot) {
            uint bits = probe_candidate_word(pixel, slot / 32);
            if ((bits & (1u << uint(slot % 32))) != 0u) ++candidates;
        }
        result = vec4(float(candidates) / 255., 0, 0, 1);
        return;
    }
    vec4 h = inverse(test_clip) * vec4(gl_FragCoord.xy / test_extent * 2.0 - 1.0, d * 2.0 - 1.0, 1);
    vec3 e = vec3(0);
    sample_probe_irradiance(h.xyz / h.w, vec3(0, 0, 1), e);
    result = vec4(e / 4.0, 1);
}
)glsl";
    renderer::Shader shader;

    CHECK(shader.build("tiled/all-volume reference", vertex, fragment, error));
    unsigned depth = 0;

    glGenTextures(1, &depth);
    renderer::FrameBuffer target;
    renderer::Camera camera;
    // Resize and partial/empty tiles; selected IDs cross the 32-bit word boundary.
    unsigned iteration = 0;

    // Try each frame size.
    for (const auto [width, height] :
         {std::pair{35, 19}, std::pair{17, 17}, std::pair{1, 1}, std::pair{35, 19}}) {
        // The fourth run changes the projection.
        if (iteration++ == 3) {
            camera.projection =
                renderer::perspective_reversed(1.0f, float(width) / float(height), 0.1f, 10);
            camera.view = renderer::look_along({0, 0, 2}, {0, 0, -1}, {0, 1, 0});
        }

        CHECK(target.create(width, height, error));
        const auto clip = renderer::multiply(camera.projection, camera.view);

        const auto depth_at = [&](float z) {
            return ((clip[10] * z + clip[14]) / (clip[11] * z + clip[15]) + 1) * 0.5f;
        };
        std::vector<float> depths(std::size_t(width) * height, depth_at(0));

        // Fill each row.
        for (int y = 0; y < height; ++y) {
            // Each column.
            for (int x = 0; x < width; ++x) {
                // Odd columns in the middle band are nearer.
                if (x >= 16 && x < 32 && (x & 1)) {
                    depths[std::size_t(y) * width + x] = depth_at(0.75f);
                }

                // The lower right corner is empty.
                if (x >= 32 && y >= 16) {
                    depths[std::size_t(y) * width + x] = 0;
                }
            }
        }

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_DEPTH_COMPONENT32F,
            width,
            height,
            0,
            GL_DEPTH_COMPONENT,
            GL_FLOAT,
            depths.data()
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        probes.select_visible_regions(depth, camera, width, height);
        float receiver_override = -1;
        bool count_candidates = false;

        const auto draw = [&](int mode, bool depth_matched = true) {
            glBindFramebuffer(GL_FRAMEBUFFER, target.id());
            glViewport(0, 0, width, height);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE);
            shader.use();
            probes.bind(shader, scene::Layer::Terrain, false, &camera, depth_matched);

            // Set the selection mode.
            if (mode) {
                glUniform1i(shader.uniform("probe_gpu_selection"), mode);
            }

            glUniform1i(shader.uniform("receiver_depth"), 0);
            glUniform1f(shader.uniform("receiver_override"), receiver_override);
            glUniform1i(shader.uniform("test_candidates"), count_candidates ? 1 : 0);
            glUniform2f(shader.uniform("test_extent"), float(width), float(height));
            const auto clip = renderer::multiply(camera.projection, camera.view);
            glUniformMatrix4fv(shader.uniform("test_clip"), 1, GL_FALSE, clip.data());
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, depth);
            glBindVertexArray(vao);
            openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
            return target.read_rgba();
        };
        const auto tiled = draw(1), reference = draw(2);

        CHECK(draw(0, false) == draw(2, false));
        renderer::render_opt::set(renderer::render_opt::Opt::ProbeTranslucentTiles, false);
        CHECK(draw(0, false) == draw(2, false));
        renderer::render_opt::set(renderer::render_opt::Opt::ProbeTranslucentTiles, true);
        CHECK(tiled.size() == reference.size());

        // Tiled and reference results match.
        for (std::size_t i = 0; i < tiled.size(); ++i) {
            CHECK(std::abs(int(tiled[i]) - int(reference[i])) <= 1);
        }

        // The first wide run counts candidates.
        if (width == 35 && iteration == 1) {
            count_candidates = true;
            const auto broad_counts = draw(0, false), full_counts = draw(2, false);
            unsigned broad_total = 0, full_total = 0;

            // Broad counts never pass full counts.
            for (std::size_t at = 0; at < broad_counts.size(); at += 4) {
                CHECK(broad_counts[at] <= full_counts[at]);
                broad_total += broad_counts[at];
                full_total += full_counts[at];
            }

            CHECK(broad_total < full_total);
            std::printf("Translucent probe candidates: %u -> %u\n", full_total, broad_total);
            count_candidates = false;
            // Green, blue and yellow locals must coexist in one image.
            const Float3 receiver{2.f * 4.5f / 35.f - 1, 2.f * 8.5f / 19.f - 1, 0};

            const float weak_support =
                lighting::probe_grid_support(regions[3], receiver, {0, 0, 1}, .02f, {});
            CHECK(weak_support > 0 && weak_support < .2f);
            CHECK(tiled[(8 * width + 4) * 4 + 1] > 0);
            CHECK(
                tiled[(8 * width + 4) * 4] > 0 && tiled[(8 * width + 4) * 4 + 2] > 0
            );  // Three overlapping locals contribute green, blue and magenta.
            CHECK(tiled[(8 * width + 20) * 4 + 2] > 0);
            CHECK(tiled[(8 * width + 30) * 4] > 0 && tiled[(8 * width + 30) * 4 + 1] > 0);
        }

        // The first wide run checks blended receivers.
        if (width == 35 && iteration == 1) {
            // Opaque geometry lies at z=0, but a blended receiver lies in the
            // separate z=0.75 region. Its GI must not use opaque depth masks.
            const auto replace_depth = [&](float z) {
                depths.assign(depths.size(), depth_at(z));
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, depth);
                glTexSubImage2D(
                    GL_TEXTURE_2D,
                    0,
                    0,
                    0,
                    width,
                    height,
                    GL_DEPTH_COMPONENT,
                    GL_FLOAT,
                    depths.data()
                );
            };
            replace_depth(0);
            probes.select_visible_regions(depth, camera, width, height);
            replace_depth(0.75f);
            const auto blended = draw(0, false), blended_reference = draw(2);

            CHECK(blended == blended_reference);
            CHECK(blended != draw(1));  // The fixture actually excludes its region.
            CHECK(blended[(8 * width + 16) * 4 + 2] > 0);
            // A subsequent depth-matched bind must restore tiled selection.
            CHECK(draw(0) == draw(1));
        }

        const float saved_x = camera.projection[12];

        camera.projection[12] += 1.5f;
        const auto secondary = draw(0), secondary_reference = draw(2);

        // Secondary results match.
        for (std::size_t i = 0; i < secondary.size(); ++i) {
            CHECK(std::abs(int(secondary[i]) - int(secondary_reference[i])) <= 1);
        }

        camera.projection[12] = saved_x;
        depths.assign(depths.size(), 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, 0, width, height, GL_DEPTH_COMPONENT, GL_FLOAT, depths.data()
        );
        probes.select_visible_regions(depth, camera, width, height);
        const auto empty = draw(1);

        // Empty results are black.
        for (std::size_t i = 0; i < empty.size(); i += 4) {
            CHECK(empty[i] == 0 && empty[i + 1] == 0 && empty[i + 2] == 0);
        }

        // Empty opaque tiles must retain lighting for blended geometry at any depth.
        for (const float z : {-0.25f, 0.f, .75f}) {
            receiver_override = depth_at(z);
            CHECK(draw(0, false) == draw(2, false));
        }

        target.release();
    }

    closed_shell_winding();
    translucent_region_scene(base, regions);
    CHECK(glGetError() == GL_NO_ERROR);
    probes.release();
    shader.release();
    glDeleteTextures(1, &depth);
    renderer::render_opt::reset();
}

// Borrows fixture resources while checking primary and secondary GPU lookup tables.
struct RegionLookup {
    lighting::ProbeSelection& selection;            // Selector under test.
    renderer::Shader& shader;                       // Lookup readback shader.
    renderer::FrameBuffer& target;                  // Owns readback pixels.
    unsigned vao;                                   // Borrowed fullscreen vertex array.
    const std::vector<lighting::ProbeGrid>& grids;  // Authored region bounds.
    std::vector<std::vector<std::uint8_t>>* captures = nullptr;

    // Checks GPU ordering against an independent CPU bounds-distance sort.
    void check(const renderer::Camera& view, bool masks = false, bool broad = false) {
        glBindFramebuffer(GL_FRAMEBUFFER, target.id());
        glViewport(0, 0, 133, 1);
        shader.use();
        selection.bind(shader, &view, false);
        glUniform1i(shader.uniform("read_masks"), masks ? (broad ? 2 : 1) : 0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glBindVertexArray(vao);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = target.read_rgba();
        std::vector<std::pair<float, unsigned>> expected;

        // Check each grid.
        for (unsigned i = 0; i < grids.size(); ++i) {
            const auto& grid = grids[i];
            float left = INFINITY, right = -INFINITY;

            // Each corner.
            for (unsigned corner = 0; corner < 8; ++corner) {
                const auto p = grid.frame.to_world(
                    {corner & 1 ? .001f : 0.f, corner & 2 ? .2f : 0.f, corner & 4 ? .2f : 0.f}
                );
                left = std::min(left, grid.origin[0] + p[0]);
                right = std::max(right, grid.origin[0] + p[0]);
            }

            // Grids outside the view are skipped.
            if (left + view.view[12] > 1.0f || right + view.view[12] < -1.0f) {
                continue;
            }

            auto local = grid.frame.to_local(
                {view.position[0] - grid.origin[0],
                 view.position[1] - grid.origin[1],
                 view.position[2] - grid.origin[2]}
            );
            const float dx = local[0] - std::clamp(local[0], 0.f, .001f);
            const float dy = local[1] - std::clamp(local[1], 0.f, .2f);
            const float dz = local[2] - std::clamp(local[2], 0.f, .2f);

            expected.emplace_back(dx * dx + dy * dy + dz * dz, i);
        }

        std::sort(expected.begin(), expected.end());
        const auto count = static_cast<unsigned>(std::min<std::size_t>(128, expected.size()));

        CHECK(pixels[0] == count && pixels[1] == 0);

        // Each slot.
        for (unsigned slot = 0; slot < count; ++slot) {
            unsigned id =
                pixels[std::size_t{slot + 1} * 4] + 256u * pixels[std::size_t{slot + 1} * 4 + 1];
            CHECK(id == expected[slot].second);
        }

        // All four mask words must include every selected region, including bit 127.
        if (masks) {
            CHECK(
                std::all_of(pixels.begin() + std::ptrdiff_t{129} * 4, pixels.end(), [](auto byte) {
                    return byte == 255;
                })
            );
        }

        // Keep the capture when asked.
        if (captures) {
            captures->push_back(pixels);
        }
    }
};

// Builds the texture-buffer readback program used by the region-order fixture.
void build_region_lookup(renderer::Shader& shader, std::string& error) {
    CHECK(shader.build(
        "nearest region lookup",
        vertex,
        R"glsl(#version 410 core
uniform usamplerBuffer probe_region_masks;
uniform int read_masks;
layout(location=0) out vec4 result;
void main() {
    int slot = int(gl_FragCoord.x);
    // This fixture has one tile: the broad mask follows its four opaque words.
    int at = slot >= 129 && read_masks == 2 ? slot + 4 : slot;
    uint value = slot < 129 || read_masks != 0 ? texelFetch(probe_region_masks, at).r : 0u;
    result = vec4(float(value & 255u), float((value >> 8u) & 255u),
                  float((value >> 16u) & 255u), float(value >> 24u)) / 255.0;
}
)glsl",
        error
    ));
}

// Includes a distance tie and an off-frustum region above ID 512 in a full 1,024-region selection.
std::vector<lighting::ProbeGrid> closest_region_grids() {
    std::vector<lighting::ProbeGrid> grids(1024);

    // Place each grid.
    for (unsigned i = 0; i < grids.size(); ++i) {
        // Keep the distance-sort fixture away from the frustum's numerical tolerance band.
        grids[i].origin = {static_cast<float>(1023 - i) * 0.0005f, -0.1f, -0.1f};
        grids[i].spacing = {0.001f, 0.2f, 0.2f};
        grids[i].dimensions = {2, 2, 2};
        const float angle = float(i % 7) * .17f;

        grids[i].frame.axis = {std::cos(angle), std::sin(angle)};
        grids[i].frame.pitch = {std::cos(angle * .3f), std::sin(angle * .3f)};
        grids[i].frame.roll = {std::cos(angle * .7f), std::sin(angle * .7f)};
    }

    grids[1022].origin[0] = 0;  // Equal distance must keep the smaller ID first.
    grids[1021].origin[0] = 2;  // Off-frustum, even when closest to the camera.

    return grids;
}

// Read the actual GPU lookup through the same texture-buffer view as lighting.
void closest_regions(unsigned vao, std::vector<std::vector<std::uint8_t>>* captures = nullptr) {
    // Skip without tiled probes.
    if (!lighting::ProbeSelection::supported()) {
        return;
    }

    auto grids = closest_region_grids();
    std::vector<unsigned> offsets(grids.size());

    // Each offset.
    for (unsigned i = 0; i < offsets.size(); ++i) {
        offsets[i] = i * 64;
    }

    lighting::ProbeSelection selection;
    std::string error;

    CHECK(selection.prepare(grids, offsets, error));
    renderer::Shader shader;

    build_region_lookup(shader, error);
    unsigned depth = 0;

    glGenTextures(1, &depth);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, depth);
    float d = 0.5f;

    glTexImage2D(
        GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 1, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &d
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    renderer::FrameBuffer target;

    CHECK(target.create(133, 1, error));
    renderer::Camera camera;
    RegionLookup lookup{selection, shader, target, vao, grids, captures};

    selection.dispatch(depth, camera, 1, 1);
    lookup.check(camera, true);  // All four words, including bit 127, must be set.
    lookup.check(camera, true, true);
    auto secondary = camera;

    secondary.position[0] = 2;
    secondary.view[12] = 0.01f;
    lookup.check(secondary);
    lookup.check(camera);  // Secondary selection must preserve the primary lookup.
    auto offscreen = camera;

    offscreen.view[12] = 4;
    lookup.check(offscreen);  // No visible regions must produce count zero.
    camera.position[0] = 0.3f;
    selection.dispatch(depth, camera, 1, 1);
    lookup.check(camera);
    CHECK(glGetError() == GL_NO_ERROR);
    selection.release();
    shader.release();
    target.release();
    glDeleteTextures(1, &depth);
}

void camera_regions(renderer::Shader& shader, renderer::FrameBuffer& frame, unsigned vao) {
    lighting::ProbeGrid base_grid;

    base_grid.spacing = {64, 64, 64};
    base_grid.dimensions = {5, 2, 2};
    auto base = lighting::ProbeVolume::allocate(base_grid);

    // Mark every probe valid.
    for (auto& p : base.probes) {
        p.valid = true;
    }

    // Fill the irradiance.
    for (auto& e : base.irradiance) {
        e = {1, 0, 0};
    }

    // Fill the moments.
    for (auto& m : base.distance_moments) {
        m = {1024, 1024 * 1024};
    }

    std::vector<lighting::ProbeVolume> regions;

    // Make three regions.
    for (unsigned i = 0; i < 3; ++i) {
        auto grid = base_grid;

        grid.origin = {float(i) * 4, 0, 0};
        grid.spacing = {4, 4, 2};
        grid.dimensions = {5, 5, 9};
        auto region = lighting::ProbeVolume::allocate(grid);

        // Mark every probe valid.
        for (auto& p : region.probes) {
            p.valid = true;
            p.offset = {0.05f, 0, 0};
        }

        // Fill the irradiance.
        for (auto& e : region.irradiance) {
            e = i == 0   ? Float3{0, .03125f, 0}
                : i == 1 ? Float3{0, 0, .03125f}
                         : Float3{1, .03125f, 0};
        }

        // Fill the moments.
        for (auto& m : region.distance_moments) {
            m = {1024, 1024 * 1024};
        }

        regions.push_back(std::move(region));
    }

    std::array<std::array<float, 4>, 8> points{}, directions{};

    // Eight points.
    for (unsigned i = 0; i < 8; ++i) {
        points[i] = {8 + float(i) * 4, 8, 1 + float(i) * 2, 1};
        directions[i] = {0, 0, 1, 0};
    }

    // Run four variants.
    for (int variant = 0; variant < 4; ++variant) {
        // Variant 1 invalidates region 1.
        if (variant == 1) {
            // Each probe.
            for (auto& p : regions[1].probes) {
                p.valid = false;
            }
        }

        // Variant 2 occludes region 0.
        if (variant == 2) {
            // Each texel.
            for (auto& m : regions[0].distance_moments) {
                m = {0.001f, 0.000001f};
            }
        }

        // Variant 3 adds enough regions to fall back.
        if (variant == 3) {
            regions.resize(1025, regions.back());  // Force three-slot streaming fallback.
        }

        lighting::ProbeLighting probes;
        std::string error;

        CHECK(probes.upload_regions(
            openrac::test::gpu_probes(base), openrac::test::gpu_regions(regions), error
        ));

        // The fallback has no compute selection.
        if (variant == 3) {
            CHECK(!probes.compute_selection());
        }

        struct Step {
            float camera, seconds;
        };

        // Step through each camera move.
        for (const auto step :
             {Step{8, 0.1f},
              Step{8, 1},
              Step{120, 0.1f},
              Step{120, 1},
              Step{24, 1},
              Step{24, 0.1f},
              Step{200, 0.1f},
              Step{200, 1},
              Step{8, 1}}) {
            probes.update_regions({step.camera, 8, 8}, step.seconds);
            std::array<lighting::WeightedProbeRegion, lighting::kDenseProbeSlots> weighted{};

            // Read each slot.
            for (unsigned slot = 0; slot < lighting::kDenseProbeSlots; ++slot) {
                const auto& selected = probes.region_slots()[slot];

                // Used slots point at their region.
                if (selected.region >= 0) {
                    weighted[slot] = {&regions[selected.region], selected.weight};
                }
            }

            glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
            glViewport(0, 0, 8, 1);
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            shader.use();
            probes.bind(shader, scene::Layer::Terrain);
            glUniform4fv(shader.uniform("positions"), 8, points[0].data());
            glUniform4fv(shader.uniform("normals"), 8, directions[0].data());
            glBindVertexArray(vao);
            openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
            const auto pixels = frame.read_rgba();

            // Check each point.
            for (unsigned i = 0; i < 8; ++i) {
                auto sample = lighting::sample_probe_regions(
                    base, weighted, {points[i][0], points[i][1], points[i][2]}, {0, 0, 1}
                );
                CHECK(sample && pixels[i * 4 + 3] == 255);

                // Each channel.
                for (unsigned c = 0; c < 3; ++c) {
                    CHECK(
                        std::abs(float(pixels[i * 4 + c]) / 255 * 4 - sample->irradiance[c]) < 0.02f
                    );
                }
            }

            CHECK(glGetError() == GL_NO_ERROR);
        }

        probes.release();
    }
}

void dense_sphere_fade() {
    lighting::ProbeGrid grid;

    grid.origin = {-8, -8, -8};
    grid.spacing = {16, 16, 16};
    auto base = lighting::ProbeVolume::allocate(grid);

    grid.origin = {0, 0, 0.4f};
    grid.spacing = {4, 4, 4};
    auto dense = lighting::ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& p : dense.probes) {
        p.valid = true;
    }

    lighting::ProbeLighting probes;
    std::string error;

    CHECK(probes.upload_regions(
        openrac::test::gpu_probes(base), {openrac::test::gpu_probes(dense)}, error
    ));
    probes.show_spheres = true;
    renderer::FrameBuffer frame;

    CHECK(frame.create(32, 32, error));
    renderer::TexturePool textures;
    renderer::RenderState state{textures, {frame.id(), 32, 32}, {}};
    renderer::FrameInput input;

    const auto draw = [&]() {
        glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
        glViewport(0, 0, 32, 32);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 0, 1);
        glDepthMask(GL_TRUE);
        glClearDepth(0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        // The live diagnostic draws inside a declared world bucket, not an unscoped GL callback.
#if defined(OPENRAC_VULKAN)
        // Vulkan runs its own graph.
        if (is_vulkan()) {
            vkgl::GraphExecution bucket;

            bucket.add_pass(bucket.make_pass("mobys"));
            const auto result = bucket.run([&](unsigned) { probes.draw_spheres(input, state); });

            CHECK(result);
        } else
#endif
        {
            probes.draw_spheres(input, state);
        }

        return frame.read_rgba()[(16 * 32 + 16) * 4 + 1];
    };
    probes.update_regions({0, 0, 0}, 0.125f);
    const auto partial = draw();

    probes.update_regions({0, 0, 0}, 1);
    const auto full = draw();

    CHECK(partial > 0 && full > partial);
    probes.update_regions({500, 0, 0}, 0.125f);
    const auto leaving = draw();

    CHECK(leaving > 0 && leaving < full);
    probes.update_regions({500, 0, 0}, 1);
    CHECK(draw() == 0);
    probes.update_regions({0, 0, 0}, 1);

    // Read back the selection when it ran.
    if (probes.compute_selection()) {
        unsigned depth = 0;

        glGenTextures(1, &depth);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, depth);
        std::array<float, 32 * 32> depths;

        depths.fill(0.9f);
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_DEPTH_COMPONENT32F,
            32,
            32,
            0,
            GL_DEPTH_COMPONENT,
            GL_FLOAT,
            depths.data()
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        probes.select_visible_regions(depth, input.camera, 32, 32);
        CHECK(draw() > 0);
        depths.fill(0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, 0, 32, 32, GL_DEPTH_COMPONENT, GL_FLOAT, depths.data()
        );
        probes.select_visible_regions(depth, input.camera, 32, 32);
        CHECK(draw() == 0);  // Tile masks, rather than CPU slots, control the overlay.
        glDeleteTextures(1, &depth);
    }

    probes.show_spheres = false;
    const auto calls = state.stats.draw_calls;

    CHECK(draw() == 0 && state.stats.draw_calls == calls);
    CHECK(glGetError() == GL_NO_ERROR);
    probes.release();
    frame.release();
}

// Compares resident GPU compaction against the original CPU-filtered diagnostic image.
void check_sphere_reference(
    lighting::ProbeLighting& probes,
    renderer::FrameInput& input,
    renderer::RenderState& state,
    renderer::FrameBuffer& frame
) {
    const auto gpu = frame.read_rgba();

    CHECK(!gl::is_vulkan() || probes.gpu_spheres_active());
    probes.gpu_spheres = false;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    probes.draw_spheres(input, state);
    CHECK(frame.read_rgba() == gpu);
    probes.gpu_spheres = true;
}

void sphere_overlay() {
    lighting::ProbeGrid grid;

    grid.origin = {-0.5f, 0, 0.4f};
    grid.spacing = {8, 8, 8};
    auto volume = lighting::ProbeVolume::allocate(grid);

    volume.probes[0].valid = true;
    // The visible sphere must be drawn at this relocated centre (x=0),
    // rather than the nominal x=-0.5 position.
    volume.probes[0].offset = {0.5f, 0, 0};
    volume.probes[0].relocated = true;
    volume.probes[1].valid = false;
    lighting::ProbeLighting probes;
    std::string error;

    CHECK(probes.upload(openrac::test::gpu_probes(volume), error));
    probes.show_spheres = true;
    renderer::FrameBuffer frame;
    constexpr int width = 320, height = 32;

    CHECK(frame.create(width, height, error));
    renderer::TexturePool textures;
    renderer::RenderState state{textures, {frame.id(), width, height}, {}};
    renderer::FrameInput input;

    input.camera.projection[0] = .1f;
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glDepthMask(GL_TRUE);
    glClearDepth(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    probes.draw_spheres(input, state);
    auto pixels = frame.read_rgba();
    const auto centre = (16 * width + 160) * 4;

    CHECK(pixels[centre] > pixels[centre + 1] && pixels[centre + 1] > pixels[centre + 2]);
    CHECK(pixels[(16 * width + 152) * 4] == 0);
    CHECK(state.stats.draw_calls == 1);
    check_sphere_reference(probes, input, state, frame);
    const auto invalid_centre = (16 * width + 280) * 4;

    CHECK(pixels[invalid_centre] == 0);
    probes.show_invalid_slots = true;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    probes.draw_spheres(input, state);
    pixels = frame.read_rgba();
    CHECK(pixels[invalid_centre] > pixels[invalid_centre + 1]);
    CHECK(pixels[invalid_centre + 2] > pixels[invalid_centre + 1]);
    check_sphere_reference(probes, input, state, frame);
    probes.show_invalid_slots = false;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    probes.draw_spheres(input, state);
    CHECK(frame.read_rgba()[invalid_centre] == 0);
    // A nearer opaque surface must hide the placement markers (reverse Z).
    glClearDepth(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    probes.draw_spheres(input, state);
    pixels = frame.read_rgba();
    CHECK(pixels[centre] == 0 && pixels[centre + 1] == 0 && pixels[centre + 2] == 0);
    probes.sphere_xray = true;
    probes.draw_spheres(input, state);
    pixels = frame.read_rgba();
    CHECK(pixels[centre] > 0 && pixels[centre] < 100);
    CHECK(pixels[centre] > pixels[centre + 1] && pixels[centre + 1] > pixels[centre + 2]);
    CHECK(glGetError() == GL_NO_ERROR);
    glClearDepth(0);
    probes.release();
    frame.release();
}

// Manual RGB gains affect only the primary sun, including the shadow floor.
void sunlight_rgb_correction() {
    renderer::Shader shader;
    std::string error;

    const auto source =
        std::string("#version 410 core\n") + lighting::shaders::probes_glsl + R"glsl(
uniform float test_visibility;
uniform vec4 test_selector;
layout(location = 0) out vec4 result;
void main() {
    result = vec4(probe_direct(vec3(0), vec3(0,0,1), test_selector, test_visibility), 1);
}
)glsl";
    CHECK(shader.build("sunlight RGB correction", vertex, source, error));
    renderer::FrameBuffer frame;

    CHECK(frame.create(4, 4, error));
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, 4, 4);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(shader.id());
    std::array<float, 256> lights{};

    lights[0] = .2f;
    lights[1] = .4f;
    lights[2] = .6f;
    lights[6] = -1;
    lights[8] = .1f;
    lights[9] = .05f;
    lights[10] = .1f;
    lights[14] = -1;
    glUniform4fv(shader.uniform("light_sets"), 64, lights.data());
    glUniform3f(shader.uniform("probe_sunlight_scale"), .25f, .5f, .75f);
    glUniform4f(shader.uniform("probe_point_position[0]"), 0, 0, 1, 2);
    glUniform4f(shader.uniform("probe_point_colour[0]"), .2f, .1f, 0, 0);

    // Full and zero visibility.
    for (float visibility : {1.f, 0.f}) {
        glUniform1f(shader.uniform("test_visibility"), visibility);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = frame.read_rgba();
        // The point light stays unchanged; both directionals retain their shadow floor.
        const float floor = visibility > 0 ? 1.f : .1f;
        const Float3 expected{.15f * floor + .1f, .25f * floor + .05f, .55f * floor};

        // Each channel.
        for (unsigned c = 0; c < 3; ++c) {
            CHECK(std::abs(pixels[c] / 255.f - expected[c]) < .008f);
        }
    }

    // Upward primary light cannot illuminate the upward receiver; fill and point light stay unchanged.
    glUniform4f(shader.uniform("probe_sunlight_direction"), 0, 0, 1, 1);
    glUniform1f(shader.uniform("test_visibility"), 1);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto overridden = frame.read_rgba();

    CHECK(std::abs(overridden[0] / 255.f - .2f) < .008f);
    CHECK(std::abs(overridden[1] / 255.f - .1f) < .008f);
    CHECK(std::abs(overridden[2] / 255.f - .1f) < .008f);

    scene::LevelData level;

    level.light_sets.assign(lights.begin(), lights.end());
    renderer::TexturePool textures;
    scene::LevelScene scene;
    auto& scene_lighting = lighting::use_scene_lighting(scene);

    CHECK(scene.upload(level, textures, error));
    const auto check_colour =
        [&](std::optional<Float3> colour, Float3 expected, int mode, bool fill_enabled) {
            scene_lighting.set_sunlight_colour(colour);
            scene.set_directional_light_controls(fill_enabled, std::nullopt, std::nullopt, {1, 1});
            shader.use();
            scene.bind_surface_lighting(shader, {});
            glUniform1i(shader.uniform("probe_mode"), mode);
            glUniform4f(shader.uniform("test_selector"), 1, 0, 0, 0);
            glUniform1f(shader.uniform("test_visibility"), 1);
            glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
            glViewport(0, 0, 4, 4);
            glBindVertexArray(vao);
            openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
            const auto pixels = frame.read_rgba();

            // Each channel.
            for (unsigned c = 0; c < 3; ++c) {
                CHECK(std::abs(pixels[c] / 255.f - expected[c]) < .008f);
            }
        };
    // Set 1 is dark in the fixture. Classic selects it and Enhanced ignores it.
    check_colour(Float3{.5f, .1f, 0.f}, {}, 0, true);
    check_colour(Float3{.5f, .1f, 0.f}, {.6f, .15f, .1f}, 3, true);
    check_colour(std::nullopt, {.3f, .45f, .7f}, 3, true);
    check_colour(std::nullopt, {.2f, .4f, .6f}, 3, false);
    scene.set_light_sets(std::vector<float>(256));
    check_colour(std::nullopt, {.3f, .45f, .7f}, 3, true);
    CHECK(glGetError() == GL_NO_ERROR);
    glDeleteVertexArrays(1, &vao);
    frame.release();
}

// Verify channel packing, ties-to-even, half subnormals, large distance moments,
// and partial row updates through the same RGBA/float upload path as probe atlases.
void compact_texture_uploads() {
    renderer::Shader shader;
    std::string error;

    CHECK(shader.build(
        "compact probe uploads",
        vertex,
        R"glsl(#version 410 core
uniform sampler2D source_map;
uniform vec4 expected, empty_value;
uniform int updated;
layout(location = 0) out vec4 result;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy);
    vec4 reference = updated != 0 && all(equal(at, ivec2(1, 1))) ? empty_value : expected;
    result = vec4(equal(texelFetch(source_map, at, 0), reference));
}
)glsl",
        error
    ));

    struct Case {
        unsigned format;
        std::array<float, 4> input, expected, empty;
    };

    const Case cases[] =
        {{0x8C3A, {1.0078125f, 1.0234375f, 0.5078125f, 13}, {1, 1.03125f, 0.5f, 1}, {0, 0, 0, 1}},
         {0x8230, {4788.5f, 22929732, 9, 13}, {4788.5f, 22929732, 0, 1}, {0, 0, 0, 1}},
         {0x881A,
          {-1.00048828125f, -1.00146484375f, 0x1p-24f, 1},
          {-1, -1.001953125f, 0x1p-24f, 1},
          {}}};
    renderer::FrameBuffer frame;

    CHECK(frame.create(3, 2, error));
    unsigned texture = 0, vao = 0;

    glGenTextures(1, &texture);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, 3, 2);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    shader.use();
    glUniform1i(shader.uniform("source_map"), 0);

    // Run each case.
    for (const auto& test : cases) {
        std::array<std::array<float, 4>, 6> pixels;

        pixels.fill(test.input);
        glTexImage2D(GL_TEXTURE_2D, 0, test.format, 3, 2, 0, GL_RGBA, GL_FLOAT, pixels.data());
        glUniform4fv(shader.uniform("expected"), 1, test.expected.data());
        glUniform4fv(shader.uniform("empty_value"), 1, test.empty.data());

        // Before and after an update.
        for (int updated = 0; updated < 2; ++updated) {
            if (updated) {
                const std::array<float, 4> zero{};

                glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 1, 1, GL_RGBA, GL_FLOAT, zero.data());
            }

            glUniform1i(shader.uniform("updated"), updated);
            openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
            const auto read = frame.read_rgba();

            // Report a wrong read.
            if (read[0] != 255 || read[1] != 255 || read[2] != 255 || read[3] != 255) {
                std::fprintf(
                    stderr,
                    "format %x update %d comparison %u %u %u %u\n",
                    test.format,
                    updated,
                    read[0],
                    read[1],
                    read[2],
                    read[3]
                );
            }

            // Each channel is white.
            for (auto channel : read) {
                CHECK(channel == 255);
            }
        }
    }

    CHECK(glGetError() == GL_NO_ERROR);
    glDeleteTextures(1, &texture);
    glDeleteVertexArrays(1, &vao);
}

// Checks the calls `trace` recorded in the mode `argument` (empty for the full matrix) against
// the hash of that mode, pinned before the refactor of enhanced/viewer.
void check_mode_trace(const test::GlTrace& trace, std::string_view argument) {
    // The hash of each mode.
    for (const auto& [mode, expected] :
         std::initializer_list<std::pair<std::string_view, std::string_view>>{
             {"", "cbf681e8cc2ca8e9"},
             {"--fresh-programs", "cbf681e8cc2ca8e9"},
             {"--sphere-overlays", "baf65b8795ae0d68"},
             {"--glass-cutouts", "a4f1ab6aaa61b87c"},
             {"--chrome-original", "9f23e880095c6c06"},
         }) {
        // Only the mode that ran is checked.
        if (mode == argument) {
            test::check_trace(trace, std::string("probe_gpu") + std::string(mode), expected);
        }
    }
}
}  // namespace

// Checks distinct probe values across baked row boundaries and both halves of the wider GPU atlas.
void test_wide_probe_atlas(renderer::Shader& shader, renderer::FrameBuffer& frame, unsigned vao) {
    lighting::ProbeGrid grid;

    grid.dimensions = {9, 9, 9};  // Multiple canonical and runtime rows in each sampled Z slice.
    grid.spacing = {2, 2, 2};
    auto volume = lighting::ProbeVolume::allocate(grid);

    // A unique spatial pattern exposes misplaced rows even when all visibility moments agree.
    for (std::size_t probe = 0; probe < volume.probes.size(); ++probe) {
        volume.probes[probe].valid = true;

        // Each texel.
        for (std::size_t texel = 0; texel < grid.texels_per_probe(); ++texel) {
            const auto at = probe * grid.texels_per_probe() + texel;

            volume.irradiance[at] = {0.5f, 0.25f + static_cast<float>(probe % 17) * 0.1f, 1};
            volume.distance_moments[at] = {1024, 1024 * 1024};
        }
    }

    check(volume, shader, frame, vao);

    // Try three grid angles.
    for (float angle : {.37f, .7853982f, 1.4f}) {
        volume.grid.frame.axis = {std::cos(angle), std::sin(angle)};
        volume.grid.frame.pitch = {std::cos(angle * .4f), std::sin(angle * .4f)};
        volume.grid.frame.roll = {std::cos(angle * .7f), std::sin(angle * .7f)};
        volume.grid.origin = {-4, -4, 0};
        check(volume, shader, frame, vao);
        check(volume, shader, frame, vao, nullptr, true);
    }
}

// Runs the complete sampling/material matrix with optional cold native-object lifetimes.
int main(int argc, char** argv) {
    const bool fresh_programs = argc == 2 && std::string_view(argv[1]) == "--fresh-programs";
    const bool sphere_overlays = argc == 2 && std::string_view(argv[1]) == "--sphere-overlays";
    const bool glass_cutouts = argc == 2 && std::string_view(argv[1]) == "--glass-cutouts";
    const bool chrome_original = argc == 2 && std::string_view(argv[1]) == "--chrome-original";

    // A cold-object run remains available to validate the same complete matrix.
    if (argc > 1 && !fresh_programs && !sphere_overlays && !glass_cutouts && !chrome_original) {
        std::fprintf(
            stderr,
            "usage: probe_gpu_test [--fresh-programs | --sphere-overlays | --glass-cutouts | "
            "--chrome-original]\n"
        );
        return 1;
    }

    test::GlContext context;
    std::string why;

    // Skip without a context.
    if (!context.open(why)) {
        std::printf("SKIP: %s\n", why.c_str());
        return test::kSkip;
    }
#if defined(OPENRAC_VULKAN)
    // Vulkan checks program reuse.
    if (gl::is_vulkan()) {
        vkgl::test_reuse_programs(!fresh_programs);
    }
#endif
    const std::string_view mode = argc == 2 ? std::string_view(argv[1]) : std::string_view();
    // Only the Vulkan renderer's calls are pinned: OpenGL names its objects itself.
    std::optional<test::GlTrace> trace;

    // On Vulkan, record.
    if (gl::is_vulkan()) {
        trace.emplace();
    }

    // Optional overlay tests.
    if (sphere_overlays || glass_cutouts || chrome_original) {
        // The original chrome coverage.
        if (chrome_original) {
            test::test_original_chrome_coverage();
        } else if (sphere_overlays) {
            sphere_overlay();
            dense_sphere_fade();
        } else {
            test::test_glass_cutout_coverage();
        }
#if defined(OPENRAC_VULKAN)
        // Vulkan must report no validation errors.
        if (gl::is_vulkan()) {
            CHECK(vkgl::submission_counters().validation_errors == 0);
        }
#endif
        // Pinned before the refactor of enhanced/viewer: every GL call above, in order.
        if (trace) {
            check_mode_trace(*trace, mode);
        }

        return test::result();
    }

    test::RenderTestTiming timing("probes");

    compact_texture_uploads();
    std::string fragment = "#version 410 core\n";

    fragment += lighting::shaders::probes_glsl;
    fragment += R"glsl(uniform vec4 positions[8];
uniform vec4 normals[8];
uniform int camera_biased;
uniform vec3 test_camera;
layout(location = 0) out vec4 result;
void main() {
    int index = int(gl_FragCoord.x);
    vec3 n = probe_unit(normals[index].xyz), e = vec3(0.0);
    vec3 p = positions[index].xyz;
    bool valid = dot(n, n) > 0.5
                 && (camera_biased != 0
                         ? sample_probe_irradiance(p, n, probe_surface_bias(n, test_camera - p), e)
                         : sample_probe_irradiance(p, n, e));
    result = valid ? vec4(e / 4.0, 1.0) : vec4(0.0);
}
)glsl";
    renderer::Shader shader;
    std::string error;
    std::string prepared_fragment(fragment);

    prepared_fragment
        .insert(prepared_fragment.find('\n') + 1, "#define OPENRAC_PROBE_RECEIVER_SETUP 1\n");
    CHECK(shader.build("probe prepared receiver", vertex, prepared_fragment, error));

    // Report an error.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    renderer::Shader reference;
    std::string reference_fragment(fragment);

    reference_fragment.insert(
        reference_fragment.find('\n') + 1, "#define OPENRAC_PROBE_ZERO_WEIGHT_REFERENCE 1\n"
    );
    CHECK(reference.build("probe zero-weight reference", vertex, reference_fragment, error));
    zero_weight_reference = &reference;
    renderer::FrameBuffer frame;

    CHECK(frame.create(8, 1, error));
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    timing.lap("receiver shader setup");
    test_wide_probe_atlas(shader, frame, vao);
    lighting::ProbeGrid grid;
    auto volume = lighting::ProbeVolume::allocate(grid);

    // Every probe but the fifth is valid.
    for (std::size_t p = 0; p < volume.probes.size(); ++p) {
        volume.probes[p].valid = p != 4;
        volume.probes[p].offset = {0.25f, -0.5f, 0.125f};

        // Fill each texel by direction.
        for (unsigned y = 0; y < grid.map_resolution; ++y) {
            // Each column.
            for (unsigned x = 0; x < grid.map_resolution; ++x) {
                const auto n = lighting::oct_decode(
                    {(static_cast<float>(x) + 0.5f) / grid.map_resolution,
                     (static_cast<float>(y) + 0.5f) / grid.map_resolution}
                );
                const auto at =
                    p * grid.texels_per_probe() + (y + 1) * (grid.map_resolution + 2) + x + 1;
                volume.irradiance[at] =
                    {1 + n[0] * 0.5f, 1 + n[1] * 0.5f, 0.25f + static_cast<float>(p) * 0.25f};
                volume.distance_moments[at] = {10, 120};
            }
        }
    }

    lighting::update_probe_gutters(volume);
    check(volume, shader, frame, vao);
    check(volume, shader, frame, vao, nullptr, true);
    auto nonlinear = lighting::ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (std::size_t i = 0; i < nonlinear.probes.size(); ++i) {
        nonlinear.probes[i].valid = true;

        // Each texel.
        for (std::size_t t = 0; t < grid.texels_per_probe(); ++t) {
            nonlinear.irradiance[i * grid.texels_per_probe() + t] =
                i % 2 ? Float3{1, 1, 1} : Float3{};
        }
    }

    check(nonlinear, shader, frame, vao);

    // Half the texels are bright.
    for (std::size_t i = 0; i < nonlinear.irradiance.size(); ++i) {
        nonlinear.irradiance[i] = i % (grid.map_resolution + 2) < (grid.map_resolution + 2) / 2
                                      ? Float3{1, 1, 1}
                                      : Float3{};
    }

    check(nonlinear, shader, frame, vao);
    auto bias_volume = lighting::ProbeVolume::allocate(grid);

    bias_volume.probes[7].valid = true;

    // Fill the irradiance.
    for (auto& e : bias_volume.irradiance) {
        e = {1, 2, 3};
    }

    // Fill the moments.
    for (auto& m : bias_volume.distance_moments) {
        m = {0.25f, 0.0625f};
    }

    check(bias_volume, shader, frame, vao);
    check(bias_volume, shader, frame, vao, nullptr, true, true);
    auto boundary_grid = grid;

    boundary_grid.origin[2] = -1;
    boundary_grid.dimensions[2] = 3;
    auto boundary = lighting::ProbeVolume::allocate(boundary_grid);

    // Mark every probe valid.
    for (auto& probe : boundary.probes) {
        probe.valid = true;
    }

    // Fill the moments.
    for (auto& moment : boundary.distance_moments) {
        moment = {100, 10000};
    }

    // Light the upper probes.
    for (std::size_t i = 8; i < boundary.probes.size(); ++i) {
        // Each texel.
        for (std::size_t t = 0; t < boundary_grid.texels_per_probe(); ++t) {
            boundary.irradiance[i * boundary_grid.texels_per_probe() + t] = {1, 2, 3};
        }
    }

    // Rebinding both bias sliders must change interpolation as well as moments.
    check(boundary, shader, frame, vao, nullptr, true);
    auto floor = lighting::ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& probe : floor.probes) {
        probe.valid = true;
    }

    // Light each probe.
    for (std::size_t i = 0; i < floor.probes.size(); ++i) {
        // Each texel.
        for (std::size_t t = 0; t < floor.grid.texels_per_probe(); ++t) {
            floor.irradiance[i * floor.grid.texels_per_probe() + t] =
                i < 4 ? lighting::Float3{1, 2, 3} : lighting::Float3{};
        }
    }

    const auto floor_sample = lighting::sample_probes(floor, {8, 8, 8}, {0, 0, 1});

    CHECK(floor_sample && (floor_sample->irradiance == lighting::Float3{}));
    check(floor, shader, frame, vao);

    // Sparse fallback must retain weak/zero visibility instead of restoring
    // full outdoor brightness or reporting blocked support as missing.
    for (auto& m : volume.distance_moments) {
        m = {1, 5};
    }

    check(volume, shader, frame, vao);

    // Set every moment near.
    for (auto& m : volume.distance_moments) {
        m = {0.1f, 0.01f};
    }

    check(volume, shader, frame, vao);

    // Invalidate every probe.
    for (auto& p : volume.probes) {
        p.valid = false;
    }

    check(volume, shader, frame, vao);
    // Distinct volumes exercise atlas offsets, interior replacement, smooth
    // boundary blending, invalid local fallback and local-only coverage.
    auto coarse = lighting::ProbeVolume::allocate(grid);

    // Mark every coarse probe valid.
    for (auto& p : coarse.probes) {
        p.valid = true;
    }

    // Coarse probes are red.
    for (auto& e : coarse.irradiance) {
        e = {1, 0, 0};
    }

    auto local_grid = grid;

    local_grid.origin = {4, 4, 4};
    local_grid.spacing = {2, 2, 2};
    local_grid.dimensions = {5, 5, 5};
    auto dense = lighting::ProbeVolume::allocate(local_grid);

    // Mark every dense probe valid.
    for (auto& p : dense.probes) {
        p.valid = true;
    }

    // Dense probes are blue.
    for (auto& e : dense.irradiance) {
        e = {0, 0, 1};
    }

    check(coarse, shader, frame, vao, &dense);
    check(coarse, shader, frame, vao, &dense, true);
    // Adaptive baking can retain fine spacing on one axis and coarsen the others.
    auto adaptive_grid = local_grid;

    adaptive_grid.spacing = {4, 2, 4};
    adaptive_grid.dimensions = {3, 5, 3};
    auto adaptive = lighting::ProbeVolume::allocate(adaptive_grid);

    // Mark every adaptive probe valid.
    for (auto& probe : adaptive.probes) {
        probe.valid = true;
    }

    // Adaptive probes are blue.
    for (auto& irradiance : adaptive.irradiance) {
        irradiance = {0, 0, 1};
    }

    check(coarse, shader, frame, vao, &adaptive);
    check(coarse, shader, frame, vao, &adaptive, true);
    coverage_seam(coarse, dense, shader, frame, vao);

    // Invalidate the dense probes.
    for (auto& p : dense.probes) {
        p.valid = false;
    }

    check(coarse, shader, frame, vao, &dense);

    // Mark the dense probes valid again.
    for (auto& p : dense.probes) {
        p.valid = true;
    }

    // Set the dense moments near.
    for (auto& m : dense.distance_moments) {
        m = {0.1f, 0.01f};
    }

    check(coarse, shader, frame, vao, &dense);

    // Set the dense moments far.
    for (auto& m : dense.distance_moments) {
        m = {1024, 1024 * 1024};
    }

    // Invalidate the coarse probes.
    for (auto& p : coarse.probes) {
        p.valid = false;
    }

    check(coarse, shader, frame, vao, &dense);
    check(coarse, shader, frame, vao);  // disables the preceding local uniforms
    camera_regions(shader, frame, vao);
    compute_regions(shader, frame, vao);
    std::vector<std::vector<std::uint8_t>> reference_selection;

    renderer::render_opt::set(renderer::render_opt::Opt::ProbeSelectionVariants, false);
    closest_regions(vao, &reference_selection);
    std::vector<std::vector<std::uint8_t>> split_selection;

    renderer::render_opt::set(renderer::render_opt::Opt::ProbeSelectionVariants, true);
    closest_regions(vao, &split_selection);
    CHECK(!reference_selection.empty() && split_selection == reference_selection);
    // The same primary and secondary lookup images must match across repeated graph recording.
    std::vector<std::vector<std::uint8_t>> reference_barriers;

    closest_regions(vao, &reference_barriers);
    CHECK(reference_barriers == split_selection);

    glDeleteVertexArrays(1, &vao);
    shader.release();
    reference.release();
    zero_weight_reference = nullptr;
    frame.release();
    timing.lap("sampling and region comparisons");
    material_path(scene::Layer::Terrain, 0, false);
    material_path(scene::Layer::Mobys, 0, false);
    material_path(scene::Layer::Mobys, 0, false, false, true);
    material_path(scene::Layer::Mobys, 0, false, false, false, true);
    material_path(scene::Layer::Mobys, 0, false, false, false, true, true);
    material_path(scene::Layer::Mobys, 0, false, false, false, true, true, true);
    material_path(scene::Layer::Mobys, 0, false, false, false, true, true, false, true);
    material_path(scene::Layer::Mobys, 0, false, false, false, true, false, false, false, true);
    material_path(scene::Layer::Ties, 0, false, false, false, true, false, false, false, true);
    material_path(scene::Layer::Shrubs, 0, false, false, false, true, false, false, false, true);
    material_path(scene::Layer::Mobys, 1, false);
    material_path(scene::Layer::Mobys, 2, false);
    material_path(scene::Layer::Mobys, 0, true);
    material_path(scene::Layer::Ties, 0, false, true);
    material_path(scene::Layer::Shrubs, 0, false, true);
    sphere_overlay();
    test::test_glass_cutout_coverage();
    test::test_original_chrome_coverage();
    dense_sphere_fade();
    test::test_probe_receiver_normals();
    rejected_bake_message();
    // Per-material power curve agrees with CPU luminance shaping for colour and grey.
    material_path(
        scene::Layer::Mobys, 0, false, false, false, true, true, false, false, false, 1.5f
    );
    material_path(
        scene::Layer::Mobys, 0, false, false, false, true, true, true, false, false, 1.5f
    );
    material_path(
        scene::Layer::Mobys, 0, false, false, false, true, true, false, true, false, 1.5f
    );
    sunlight_rgb_correction();
    timing.lap("material and receiver comparisons");
#if defined(OPENRAC_VULKAN)
    // Vulkan checks program reuse.
    if (gl::is_vulkan()) {
        const auto reused = vkgl::submission_counters().test_program_reuses;

        CHECK(fresh_programs ? reused == 0 : reused > 0);
        CHECK(vkgl::submission_counters().validation_errors == 0);
        vkgl::test_reuse_programs(false);
    }
#endif
    // Pinned before the refactor of enhanced/viewer: every GL call above, in order.
    if (trace) {
        check_mode_trace(*trace, mode);
    }

    return test::result();
}
