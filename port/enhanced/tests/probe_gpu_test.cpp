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

#include "enhanced/lighting/probe_depth.h"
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
#include "renderer/world/gl_world.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/vkgl.h"
#endif
#include "scene/level_renderer.h"
#include "scene/mesh_winding.h"
#include "scene/object_preview.h"
#include "tests/check.h"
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
    bool camera_bias = false,
    bool bias_occluder = false
) {
    lighting::ProbeLighting probes;
    std::string error;

    CHECK(probes.upload(openrac::test::gpu_probes(volume), error));

    // A probe set that did not start is reported.
    if (!probes.active()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return;
    }

    const auto reference_volume = packed_reference(volume);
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
                nullptr,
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
    if (layer == scene::Layer::Terrain && !glow && gl::is_vulkan()) {
        // Exercise the real prepass hook with AO disabled, then enabled. Use
        // green local captures covering the receiver's surrounding coverage
        // lattice points, including coincident replacements for the sparse probes.
        auto fallback = volume;
        fallback.grid.origin = {-4, -4, -4};
        fallback.grid.spacing = {8, 8, 8};
        auto local_grid = fallback.grid;
        local_grid.spacing = {2, 2, 2};
        local_grid.dimensions = {5, 5, 5};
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
                openrac::test::gpu_probes(fallback), {openrac::test::gpu_probes(local)}, error
            )
        );
        CHECK(scene.needs_local_light_selection());
        scene.update_lighting();
        input.after_world_depth = [&](renderer::WorldDepth world_depth) {
            scene.select_local_lights(world_depth, input.camera);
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
    CHECK(scene.needs_local_light_selection());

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
        scene.select_local_lights(world_depth, input.camera);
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
        renderer.render(input, {target.id(), 35, 19});
        const auto reference = target.read_rgba();

        CHECK(renderer.last_stats().draw_calls > 0);
        const auto centre = (9 * 35 + 17) * 4;

        CHECK(reference[centre] || reference[centre + 1] || reference[centre + 2]);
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

// Manual RGB gains affect only the primary sun.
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
        // The point light stays unchanged when both directionals are blocked.
        const Float3 expected{.15f * visibility + .1f, .25f * visibility + .05f, .55f * visibility};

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
        check(volume, shader, frame, vao, true);
    }
}

// Compare the production lookup with the same shader visiting every capture.
int brick_reference() {
    using namespace lighting;
    auto volume = ProbeVolume::allocate(ProbeGrid{});
    std::vector<BrickProbe> records;
    for (unsigned i = 0; i < 20; ++i) {
        records.push_back({{-.3f + float(i) * .035f, 0, 2}, 3, i % 7});
    }
    records.push_back({{12, 0, 2}, 3, 7});
    records.push_back({{1, 10, 2}, 8, 7, true});
    // A distant capture exercises sparse hash bounds and empty regions.
    records.push_back({{1100, 1100, 1100}, 3, 0});
    for (unsigned i = 0; i < volume.probes.size(); ++i) {
        volume.probes[i].valid = true;
        const auto count = volume.grid.texels_per_probe();
        std::fill_n(volume.irradiance.begin() + i * count, count, Float3{.4f + .1f * i, .5f, .7f});
        if (i == 7) {
            // A nearby blocker in the recorded depth map separates this capture from its receiver.
            std::fill_n(
                volume.distance_moments.begin() + i * count,
                count,
                lighting::Float2{.125f, .015625f}
            );
        }
    }
    ProbeBrickStats stats;
    const auto bricks = build_probe_bricks(records, 1, stats);
    CHECK(stats.overflow_cells > 0);
    CHECK(stats.bricks_by_size[0] > 0 && stats.bricks_by_size[2] > 0);

    ProbeLighting lighting;
    std::string error;
    auto malformed = openrac::test::gpu_probes(volume);
    malformed.grid.dimensions[0] = 0;
    CHECK(!lighting.upload_regions(openrac::test::gpu_probes(volume), {malformed}, error));
    CHECK(!lighting.active());
    CHECK(error.find("invalid probe grid extent") != std::string::npos);
    error.clear();
    const auto encoded_volume = openrac::test::gpu_probes(volume);
    CHECK(lighting.upload(encoded_volume, error));
    std::vector<std::array<float, 4>> atlas_ranges(encoded_volume.atlas_capacity());
    decode_probe_depth_local_moment_atlas(encoded_volume, atlas_ranges);
    const auto gpu_with_ranges = [&](const ProbeBricks& lookup) {
        std::vector<std::array<float, 4>> ranges;
        for (std::uint32_t id = 0; id < lookup.probe_count(); ++id) {
            ranges.push_back(atlas_ranges[lookup.probe(id).atlas_tile()]);
        }
        return lookup.gpu_lookup(ranges);
    };
    renderer::Shader shader;
    const std::string source = std::string("#version 410 core\n") + shaders::probes_glsl + R"glsl(
uniform int exhaustive;
uniform vec3 lookup_origin;
layout(location = 0) out vec4 colour;
bool reference_brick_sample(vec3 p, vec3 n, vec3 receiver, out vec3 irradiance, out float coverage) {
    irradiance = vec3(0);
    float brick_size;
    bool blend, incomplete;
    uint parent_slot;
    probe_brick_list(receiver, brick_size, blend, parent_slot, incomplete);
    coverage = probe_spatial_coverage(receiver, parent_slot);
    if (coverage <= 0.0) return false;
    uvec4 tables = probe_brick_words[3];
    vec2 atlas_extent = vec2(textureSize(probe_irradiance, 0));
    vec2 normal_pixel = 1.0 + probe_oct(n) * probe_resolution;
    float total = 0.0, facing_support = 0.0, radial_support = 0.0;
    for (uint id = 0u; id < probe_brick_word(16u); ++id) {
        accumulate_brick_probe(p, n, receiver, id, 1.0, tables,
            atlas_extent, normal_pixel, irradiance, total, facing_support, radial_support);
    }
    if (!incomplete) coverage = min(coverage, smoothstep(0.0, 1.0, 3.0 * radial_support));
    if (coverage <= 0.0) return false;
    if (total > 0.0 && facing_support > 0.0) {
        irradiance /= total;
        irradiance *= irradiance * smoothstep(0.0, .1, total / facing_support);
    }
    return true;
}
void main() {
    int i = int(gl_FragCoord.x);
    if (exhaustive == 5) {
        const uint divisors[] = uint[](1u, 2u, 3u, 7u, 255u, 256u, 65535u, 65536u,
                                       65537u, 0x80000000u, 0xffffffffu);
        uint divisor = divisors[i];
        uint reciprocal = 0xffffffffu / divisor;
        bool exact = true;
        for (uint j = 0u; j < 256u; ++j) {
            uint value = probe_region_hash(j);
            exact = exact && probe_hash_modulo(value, divisor, reciprocal) == value % divisor;
        }
        exact = exact && probe_hash_modulo(0xffffffffu, divisor, reciprocal) == 0xffffffffu % divisor;
        colour = vec4(exact ? 1.0 : 0.0);
        return;
    }
    if (exhaustive == 6 || exhaustive == 7) {
        vec3 receiver = lookup_origin + vec3(i & 7, (i >> 3) & 7, i >> 6) * 2.0 + 1.0;
        float brick_size;
        bool blend;
        uint parent_slot;
        uvec2 list = probe_brick_list(receiver, brick_size, blend, parent_slot);
        if (exhaustive == 7) {
            colour = vec4(probe_spatial_coverage(receiver, parent_slot));
            return;
        }
        bool narrow = (probe_brick_word(7u) & 2u) != 0u;
        uint hash = (2166136261u ^ uint(blend)) * 16777619u;
        for (uint k = 0u; k < list.y; ++k) {
            hash = (hash ^ probe_brick_id(probe_brick_word(14u), list.x + k, narrow)) * 16777619u;
        }
        colour = vec4(hash & 255u, (hash >> 8) & 255u, (hash >> 16) & 255u, hash >> 24) / 255.0;
        return;
    }
    vec3 p = vec3((float(i)-4.0)*.001, 0, 1);
    if (i == 2) p.x = 500;
    if (i == 3) p = vec3(0, 0, 3);
    if (i == 4) p.x = 12;
    // Just beyond every nearby sphere, but inside the interpolated coverage fringe.
    if (i == 5) p = vec3(3.5, 0, 1);
    if (i == 6) p = vec3(8, 8, 10);
    if (i == 7) p.x = 2.6;
    if (i == 8) p.x = 14.5;
    if (i == 9) p = vec3(6, 10, 1);
    if (i == 10) p = vec3(1, 10, 1);
    if (exhaustive == 4) {
        p = vec3(i == 0 ? 3.999 : i == 1 ? 4.001 : i == 2 ? 3.0 : 5.0, 2, 1);
    }
    vec3 n = vec3(0, 0, 1);
    vec3 e;
    float support;
    bool covered;
    if (exhaustive == 2 || exhaustive == 4) {
        covered = sample_probe_irradiance(p, n, n * .02, e, support);
    } else if (exhaustive == 3) {
        covered = sample_probe_sparse(p, n, n * .02, e);
    } else if (exhaustive == 1) {
        covered = reference_brick_sample(p, n, p + n * .02, e, support);
    } else {
        covered = sample_probe_bricks(p, n, p + n * .02, e, support);
    }
    colour = vec4(e, covered ? 1.0 : 0.0);
}
)glsl";
    CHECK(shader.build("brick candidate and exhaustive reference", vertex, source, error));
    if (!shader.id() || !lighting.active()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    renderer::FrameBuffer frame;
    CHECK(frame.create(11, 1, error));
    unsigned vao = 0, buffer = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &buffer);
    const auto gpu_bricks = gpu_with_ranges(bricks);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(
        GL_SHADER_STORAGE_BUFFER,
        gpu_bricks.words.size() * sizeof(std::uint32_t),
        gpu_bricks.words.data(),
        GL_STATIC_DRAW
    );
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, 11, 1);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    shader.use();
    lighting.bind(shader, scene::Layer::Terrain);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kProbeBrickStorageBinding, buffer);
    glBindVertexArray(vao);
    const auto bind_reciprocals = [&](const ProbeBrickGpuLookup& lookup) {
        const auto reciprocals = lookup.hash_reciprocals();
        glUniform1ui(shader.uniform("probe_bucket_reciprocal"), reciprocals[0]);
        glUniform1ui(shader.uniform("probe_slot_reciprocal"), reciprocals[1]);
    };
    bind_reciprocals(gpu_bricks);
    glUniform1i(shader.uniform("exhaustive"), 5);
    test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    CHECK(std::ranges::all_of(frame.read_rgba(), [](auto channel) { return channel == 255; }));
    // Compare every fine cell across complete, subdivided, missing and distant parents.
    const auto check_parent = [&](const ProbeBricks& lookup, Float3 origin) {
        renderer::FrameBuffer grid_frame;
        CHECK(grid_frame.create(512, 1, error));
        glBindFramebuffer(GL_FRAMEBUFFER, grid_frame.id());
        glViewport(0, 0, 512, 1);
        glUniform3f(shader.uniform("lookup_origin"), origin[0], origin[1], origin[2]);
        glUniform1i(shader.uniform("exhaustive"), 6);
        test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = grid_frame.read_rgba();
        CHECK(pixels.size() == 512 * 4);
        for (unsigned i = 0; i < pixels.size() / 4; ++i) {
            const Float3 receiver{
                origin[0] + float(i & 7) * 2 + 1,
                origin[1] + float((i >> 3) & 7) * 2 + 1,
                origin[2] + float(i >> 6) * 2 + 1
            };
            bool blend;
            const auto ids = lookup.candidates(receiver, &blend);
            std::uint32_t hash = (2166136261u ^ unsigned(blend)) * 16777619u;
            for (auto id : ids) {
                hash = (hash ^ id) * 16777619u;
            }
            for (unsigned byte = 0; byte < 4; ++byte) {
                CHECK(pixels[4 * i + byte] == ((hash >> (8 * byte)) & 255u));
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, grid_frame.id());
        glUniform1i(shader.uniform("exhaustive"), 7);
        test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto coverage = grid_frame.read_rgba();
        for (unsigned i = 0; i < coverage.size() / 4; ++i) {
            const Float3 receiver{
                origin[0] + float(i & 7) * 2 + 1,
                origin[1] + float((i >> 3) & 7) * 2 + 1,
                origin[2] + float(i >> 6) * 2 + 1
            };
            const int expected = int(std::round(lookup.spatial_coverage(receiver) * 255));
            CHECK(std::abs(int(coverage[4 * i]) - expected) <= 1);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
        glViewport(0, 0, 11, 1);
    };
    for (Float3 origin :
         {Float3{0, 0, 0},
          Float3{-16, -16, 0},
          Float3{16, 0, 0},
          Float3{512, 0, 0},
          Float3{1088, 1088, 1088}}) {
        check_parent(bricks, origin);
    }
    glUniform1i(shader.uniform("exhaustive"), 0);
    test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto accelerated = frame.read_rgba();
    glUniform1i(shader.uniform("exhaustive"), 1);
    test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    CHECK(frame.read_rgba() == accelerated);
    CHECK(accelerated[0] > 0 && accelerated[3] == 255);
    CHECK(accelerated[2 * 4 + 3] == 0);
    CHECK(accelerated[3 * 4] == 0 && accelerated[3 * 4 + 3] == 255);
    CHECK(accelerated[4 * 4] == 0 && accelerated[4 * 4 + 3] == 255);
    glUniform1i(shader.uniform("probe_has_bricks"), 1);
    glUniform1i(shader.uniform("exhaustive"), 2);
    test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto combined = frame.read_rgba();
    glUniform1i(shader.uniform("exhaustive"), 3);
    test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto sparse = frame.read_rgba();

    // Empty space uses sparse light. Covered space remains dark if every probe is occluded or behind the receiver.
    for (int i : {5, 6}) {
        CHECK(combined[i * 4] > 0 && combined[i * 4 + 3] == 255);
        CHECK(
            std::equal(
                combined.begin() + i * 4, combined.begin() + i * 4 + 4, sparse.begin() + i * 4
            )
        );
    }
    CHECK(combined[3 * 4] == 0 && combined[3 * 4 + 3] == 255);
    CHECK(combined[9 * 4] < sparse[9 * 4]);
    CHECK(combined[5 * 4] != combined[6 * 4]);
    // A blocked local capture stays black even where the sparse grid sees light.
    CHECK(sparse[4 * 4] > 0);
    CHECK(combined[4 * 4] == 0 && combined[4 * 4 + 3] == 255);
    CHECK(sparse[10 * 4] > 0);
    CHECK(combined[10 * 4] == 0 && combined[10 * 4 + 3] == 255);
    CHECK(combined[2 * 4 + 3] == 0);
    // The edge of a brick sphere blends between its local and sparse lighting.
    CHECK(combined[7 * 4] > std::min(accelerated[7 * 4], sparse[7 * 4]));
    CHECK(combined[7 * 4] < std::max(accelerated[7 * 4], sparse[7 * 4]));
    // The same fade applies when distance moments darken the local sample.
    CHECK(accelerated[8 * 4] == 0 && accelerated[8 * 4 + 3] == 255);
    CHECK(combined[8 * 4] > 0 && combined[8 * 4] < sparse[8 * 4]);

    // Two capped cells share only one probe. Candidates blend smoothly at the common face,
    // and a completely blocked field must not introduce light across that face.
    std::vector<BrickProbe> capped{{{4, 2, 3}, 8, 3}};
    std::vector<BrickReceiver> witnesses;
    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned i = 0; i < 32; ++i) {
            witnesses.push_back({{(side ? 5.f : 2.75f) + float(i) / 64, 2, 1}, {0, 0, 1}});
            if (i) {
                capped.push_back({{float(side * 2 + 3), 2, 3}, 8, side ? 6u : 0u});
            }
        }
    }
    const BrickSelection selection{
        witnesses, [&](const BrickProbe& probe, const BrickReceiver& receiver) {
            const unsigned side = receiver.position[0] >= 4 ? 1 : 0;
            const unsigned i = unsigned((receiver.position[0] - (side ? 5.f : 2.75f)) * 64);
            return &probe == &capped[i ? side * 31 + i : 0];
        }
    };
    const auto draw_boundary = [&] {
        const auto lookup = build_probe_bricks(capped, 1, stats, false, selection);
        const auto gpu = gpu_with_ranges(lookup);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        glBufferData(
            GL_SHADER_STORAGE_BUFFER,
            gpu.words.size() * sizeof(std::uint32_t),
            gpu.words.data(),
            GL_STATIC_DRAW
        );
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kProbeBrickStorageBinding, buffer);
        bind_reciprocals(gpu);
        check_parent(lookup, {0, 0, 0});
        glUniform1i(shader.uniform("exhaustive"), 4);
        test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        return frame.read_rgba();
    };
    const auto blended_boundary = draw_boundary();
    CHECK(std::abs(int(blended_boundary[0]) - int(blended_boundary[4])) <= 1);
    CHECK(blended_boundary[8] != blended_boundary[12]);
    for (auto& probe : capped) {
        probe.tile = 7;
    }
    const auto blocked_boundary = draw_boundary();
    CHECK(blocked_boundary[0] <= 1 && blocked_boundary[4] <= 1);

    glDeleteBuffers(1, &buffer);
    glDeleteVertexArrays(1, &vao);
    return test::result();
}

// Runs the complete sampling/material matrix with optional cold native-object lifetimes.
int main(int argc, char** argv) {
    const bool fresh_programs = argc == 2 && std::string_view(argv[1]) == "--fresh-programs";
    const bool sphere_overlays = argc == 2 && std::string_view(argv[1]) == "--sphere-overlays";
    const bool glass_cutouts = argc == 2 && std::string_view(argv[1]) == "--glass-cutouts";
    const bool chrome_original = argc == 2 && std::string_view(argv[1]) == "--chrome-original";
    const bool bricks = argc == 2 && std::string_view(argv[1]) == "--brick-reference";

    // A cold-object run remains available to validate the same complete matrix.
    if (argc > 1 && !fresh_programs && !sphere_overlays && !glass_cutouts && !chrome_original
        && !bricks) {
        std::fprintf(
            stderr,
            "usage: probe_gpu_test [--fresh-programs | --sphere-overlays | --glass-cutouts | "
            "--chrome-original | --brick-reference]\n"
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
    if (bricks) {
        return brick_reference();
    }
#if defined(OPENRAC_VULKAN)
    // Vulkan checks program reuse.
    if (gl::is_vulkan()) {
        vkgl::test_reuse_programs(!fresh_programs);
    }
#endif
    // Optional overlay tests.
    if (sphere_overlays || glass_cutouts || chrome_original) {
        // The original chrome coverage.
        if (chrome_original) {
            test::test_original_chrome_coverage();
        } else if (sphere_overlays) {
            sphere_overlay();
        } else {
            test::test_glass_cutout_coverage();
        }
#if defined(OPENRAC_VULKAN)
        // Vulkan must report no validation errors.
        if (gl::is_vulkan()) {
            CHECK(vkgl::submission_counters().validation_errors == 0);
        }
#endif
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
    CHECK(shader.build("probe prepared receiver", vertex, fragment, error));

    // Report an error.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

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
    check(volume, shader, frame, vao, true);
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
    check(bias_volume, shader, frame, vao, true, true);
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
    check(boundary, shader, frame, vao, true);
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
    glDeleteVertexArrays(1, &vao);
    shader.release();
    frame.release();
    timing.lap("sparse probe sampling");
    closed_shell_winding();
    auto coarse_grid = grid;
    coarse_grid.origin = {-8, -8, -8};
    coarse_grid.spacing = {16, 16, 16};
    coarse_grid.dimensions = {2, 2, 2};
    auto coarse = lighting::ProbeVolume::allocate(coarse_grid);
    for (auto& probe : coarse.probes) {
        probe.valid = true;
    }
    for (auto& texel : coarse.irradiance) {
        texel = {0.25f, 0.25f, 0.25f};
    }
    for (auto& moments : coarse.distance_moments) {
        moments = {1024, 1024 * 1024};
    }
    auto local_grid = coarse_grid;
    local_grid.origin = {-4, -4, -4};
    local_grid.spacing = {2, 2, 2};
    local_grid.dimensions = {5, 5, 5};
    auto local = lighting::ProbeVolume::allocate(local_grid);
    for (auto& probe : local.probes) {
        probe.valid = true;
    }
    for (auto& texel : local.irradiance) {
        texel = {0.5f, 1.0f, 0.5f};
    }
    for (auto& moments : local.distance_moments) {
        moments = {1024, 1024 * 1024};
    }
    translucent_region_scene(coarse, {local});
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
    return test::result();
}
