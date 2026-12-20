// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shader bindings and development overlays for the resident probe lighting.

#include "enhanced/viewer/probe_lighting.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string_view>

#include "common/env.h"
#include "common/log.h"
#include "enhanced/viewer/shader_sources.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"

namespace openrac::lighting {
using namespace openrac::gl;

std::string probe_shader_source(std::string source) {
    return shader_sources::probe_shader_source(
        std::move(source), shader_sources::runtime_options()
    );
}

std::string probe_mesh_fragment(std::string source) {
    return shader_sources::probe_mesh_fragment(
        std::move(source), shader_sources::runtime_options()
    );
}

std::string probe_early_fragment(std::string source) {
    return shader_sources::probe_early_fragment(
        std::move(source), shader_sources::runtime_options()
    );
}

void ProbeLighting::apply_view_settings() {
    const auto view = env::value(env::Var::ProbeView).value_or(std::string_view{});

    // OPENRAC_PROBE_VIEW chooses the starting view mode.
    if (!view.empty()) {
        // Map the view's name to its mode.
        if (view == "original") {
            mode = 0;
        } else if (view == "combined") {
            mode = 1;
        } else if (view == "indirect") {
            mode = 2;
        } else if (view == "direct") {
            mode = 3;
        } else if (view == "coverage") {
            mode = 4;
        } else {
            throw std::runtime_error("unknown OPENRAC_PROBE_VIEW");
        }
    }

    backlight = env::flag(env::Var::ProbeBacklight);
    const auto sphere_view = env::value(env::Var::ProbeSpheres).value_or(std::string_view{});

    sphere_xray = sphere_view == "xray";
    all_volume_bounds = sphere_view == "all";
    show_spheres = sphere_view == "1" || sphere_xray || all_volume_bounds;
    environment_spheres = show_spheres;

    // Explain the sphere colours once when the spheres are shown.
    if (show_spheres) {
        log::info(
            "probe spheres: actual positions within {} grid spacings of camera; cyan "
            "sparse, green dense, gold relocated. Magenta with invalid slots enabled.",
            sphere_xray ? 10 : 5
        );
    }
}

int ProbeLighting::receiver_for_layer(scene::Layer layer, bool all_static_receivers) const {
    const bool static_receiver =
        layer == scene::Layer::Terrain
        || ((active() || all_static_receivers)
            && (layer == scene::Layer::Ties || layer == scene::Layer::Shrubs));

    // Static receivers are 1.
    if (static_receiver) {
        return 1;
    }

    // Mobys are 2; anything else receives nothing.
    return layer == scene::Layer::Mobys ? 2 : 0;
}

int ProbeLighting::mode_for_layer(scene::Layer layer, bool all_static_receivers) const {
    return active() && receiver_for_layer(layer, all_static_receivers) ? view_mode() : 0;
}

void ProbeLighting::bind(
    const renderer::Shader& shader,
    scene::Layer layer,
    bool all_static_receivers,
    const renderer::Camera* camera
) const {
    // Probe lighting needs enhanced rendering.
    if (!enhanced_rendering_available()) {
        return;
    }

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kProbeBrickStorageBinding, m_brick_buffer);
    glUniform1i(shader.uniform("probe_has_bricks"), m_brick_buffer != 0);
    glUniform1i(shader.uniform("probe_brick_debug"), m_brick_debug);
    glUniform1ui(shader.uniform("probe_bucket_reciprocal"), m_brick_hash_reciprocals[0]);
    glUniform1ui(shader.uniform("probe_slot_reciprocal"), m_brick_hash_reciprocals[1]);
    m_environment.bind(shader, active() && reflections, camera);
    const int receiver = receiver_for_layer(layer, all_static_receivers);

    bind_controls(shader, layer, all_static_receivers);

    // Programs that do not receive probe light need nothing more.
    if (!active() || !receiver) {
        return;
    }

    bind_grids(shader);
}

void ProbeLighting::bind_controls(
    const renderer::Shader& shader, scene::Layer layer, bool all_static_receivers
) const {
    const int receiver = receiver_for_layer(layer, all_static_receivers);
    const bool classic_directional_response = directional_light_gains().has_value();

    glUniform1i(shader.uniform("probe_receiver"), receiver);
    glUniform1i(shader.uniform("probe_mode"), mode_for_layer(layer, all_static_receivers));
    const int look_count =
        active() && receiver && view_mode() == 1 ? static_cast<int>(m_look_uniforms.size() / 8) : 0;
    glUniform1i(shader.uniform("probe_look_count"), look_count);

    // Look regions are sent only when there are any.
    if (look_count) {
        glUniform4fv(shader.uniform("probe_look[0]"), look_count * 2, m_look_uniforms.data());
    }

    glUniform1f(shader.uniform("probe_gi_multiplier"), gi_multiplier);
    const bool terrain = layer == scene::Layer::Terrain;
    const bool relight_terrain = terrain && active() && m_grid.game_version.starts_with("rac2-");

    glUniform1i(
        shader.uniform("probe_terrain_directional_only"),
        relight_terrain || (classic_directional_response && receiver == 1) ? 1 : 0
    );
    glUniform1f(
        shader.uniform("probe_terrain_albedo"),
        terrain && !relight_terrain ? m_terrain_vertex_albedo : 0
    );
    // Going Commando and Up Your Arsenal retain the authored moby ambient floor.
    glUniform1i(
        shader.uniform("probe_retail_anchor"),
        active()
            && (m_grid.game_version.starts_with("rac2-")
                || m_grid.game_version.starts_with("rac3-"))
    );
    bind_sunlight(shader);
    glUniform1f(shader.uniform("probe_view_bias"), view_bias);
    glUniform1i(shader.uniform("probe_effect"), 0);
    glUniform1i(
        shader.uniform("probe_backlight"), backlight || classic_directional_response ? 1 : 0
    );
    glUniform1i(shader.uniform("probe_irradiance"), kProbeUnits[0]);
    glUniform1i(shader.uniform("probe_moments"), kProbeUnits[1]);
    glUniform1i(shader.uniform("probe_metadata"), kProbeUnits[2]);
    glUniform1i(shader.uniform("probe_depth_ranges"), kProbeUnits[3]);
    glUniform1i(
        shader.uniform("early_ambient_probe"), active() && receiver ? m_early_ambient_probe : 0
    );
}

void ProbeLighting::bind_grids(const renderer::Shader& shader) const {
    const auto rotation = m_grid.frame.quaternion();

    glUniform4fv(shader.uniform("probe_frame"), 1, rotation.data());
    glUniform3f(
        shader.uniform("probe_origin"), m_grid.origin[0], m_grid.origin[1], m_grid.origin[2]
    );
    glUniform3f(
        shader.uniform("probe_spacing"), m_grid.spacing[0], m_grid.spacing[1], m_grid.spacing[2]
    );
    glUniform3f(
        shader.uniform("probe_dimensions"),
        static_cast<float>(m_grid.dimensions[0]),
        static_cast<float>(m_grid.dimensions[1]),
        static_cast<float>(m_grid.dimensions[2])
    );
    glUniform1f(shader.uniform("probe_resolution"), static_cast<float>(m_grid.map_resolution));
    glUniform1i(shader.uniform("probe_tiles_x"), static_cast<GLint>(m_atlas_tiles_x));

    // Bind every atlas texture at its unit.
    for (unsigned i = 0; i < m_textures.size(); ++i) {
        glActiveTexture(GL_TEXTURE0 + kProbeUnits[i]);
        glBindTexture(GL_TEXTURE_2D, m_textures[i]);
    }

    glActiveTexture(GL_TEXTURE0);
}

void ProbeLighting::bind_sunlight(const renderer::Shader& shader) const {
    // The light bank already contains the chosen RGB when the live override is active.
    const auto sunlight_scale =
        runtime_sunlight_colour ? lighting::Float3{1, 1, 1} : m_sunlight_scale;
    glUniform3f(
        shader.uniform("probe_sunlight_scale"),
        sunlight_scale[0],
        sunlight_scale[1],
        sunlight_scale[2]
    );
    glUniform1f(shader.uniform("probe_normal_bias"), normal_bias);
    const auto direction_override =
        runtime_sunlight_direction ? runtime_sunlight_direction : m_sunlight_direction;
    const auto direction = direction_override.value_or(lighting::Float3{});

    glUniform4f(
        shader.uniform("probe_sunlight_direction"),
        direction[0],
        direction[1],
        direction[2],
        direction_override.has_value() ? 1.0f : 0.0f
    );
}

void ProbeLighting::draw_spheres(
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    std::optional<lighting::Float3> player
) {
    draw_overlays(input, state);

    // The spheres draw only when asked for.
    if (!active() || !show_spheres) {
        return;
    }

    draw_volume_bounds(input, state, player);

    // The sphere shader is built on first use; a failed build turns the spheres off.
    if (!m_sphere_shader.id() && !build_sphere_shader()) {
        return;
    }

    const float range = (sphere_xray ? 10.0f : 5.0f)
                        * *std::max_element(m_grid.spacing.begin(), m_grid.spacing.end());
    m_sphere_indirect = prepare_gpu_spheres(input, range);

    // The reference also handles devices where compute preparation failed.
    if (!m_sphere_indirect) {
        prepare_cpu_spheres(input, range);

        // Nothing in range means nothing to draw.
        if (m_visible_spheres.empty()) {
            glBindVertexArray(0);
            return;
        }
    }

    glBindVertexArray(m_sphere_vao);
    bind_sphere_attributes(m_sphere_indirect ? m_sphere_culling.output() : m_sphere_buffer);
    m_sphere_shader.use();

    const auto matrix = renderer::multiply(input.camera.projection, input.camera.view);

    glUniformMatrix4fv(m_sphere_shader.uniform("view_projection"), 1, GL_FALSE, matrix.data());
    draw_sphere_passes(state);
}

void ProbeLighting::draw_overlays(const renderer::FrameInput& input, renderer::RenderState& state) {
    // The environment overlay draws while probe lighting is active.
    if (active()) {
        m_environment.draw_debug(input, state, show_environment_probes);
    }

    // The medial axis draws when asked for.
    if (active() && show_medial_axis) {
        std::string error;

        // A failing overlay is turned off after one warning.
        if (!m_medial_axis.draw(input, state, error)) {
            log::warn("medial axis overlay disabled: {}", error);
            show_medial_axis = false;
        }
    }

    // Source markers share the existing placement-overlay pass and its displayed world camera.
    if (active() && show_area_lights) {
        std::string error;

        // A failing overlay is turned off after one warning.
        if (!m_area_lights.draw(input, state, error)) {
            log::warn("ceiling area light overlay disabled: {}", error);
            show_area_lights = false;
        }
    }
}

bool ProbeLighting::build_sphere_shader() {
    std::string error;

    // A failed build turns the spheres off.
    if (!m_sphere_shader.build(
            "probe placement spheres",
            shaders::probe_spheres_vert,
            shaders::probe_spheres_frag,
            error
        )) {
        log::warn("probe spheres disabled: {}", error);
        show_spheres = false;
        return false;
    }

    glGenVertexArrays(1, &m_sphere_vao);
    glGenBuffers(1, &m_sphere_buffer);
    glGenBuffers(1, &m_sphere_indices);
    glBindVertexArray(m_sphere_vao);
    std::array<unsigned, std::size_t{12} * 8 * 6> indices{};

    std::iota(indices.begin(), indices.end(), 0u);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_sphere_indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices.data(), GL_STATIC_DRAW);

    return true;
}

void ProbeLighting::draw_sphere_passes(renderer::RenderState& state) {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_FALSE);  // diagnostic spheres never hide the scene or later markers
    // The latitude/longitude triangles have inward winding. Draw only the
    // outward-visible hemisphere to avoid alpha self-overdraw during fades.
    glEnable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glCullFace(GL_FRONT);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

    // X-ray spheres draw a second time through the scene, translucent.
    if (sphere_xray) {
        // Hidden portions are translucent and never modify scene depth.
        // Both visible and hidden portions follow the dense region's fade.
        glDepthFunc(GL_LESS);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        glUniform1f(m_sphere_shader.uniform("debug_alpha"), 0.18f);
        draw_sphere_instances(state);
        glDepthFunc(GL_GEQUAL);
    }

    glUniform1f(m_sphere_shader.uniform("debug_alpha"), 1.0f);
    draw_sphere_instances(state);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void ProbeLighting::draw_sphere_instances(renderer::RenderState& state) const {
    constexpr int kSphereVertices = 12 * 8 * 6;

#if defined(OPENRAC_VULKAN)
    // The device-generated count remains on the GPU, including empty draws.
    if (m_sphere_indirect) {
        // A GPU draw counts as one draw call.
        if (draw_gpu_spheres(state)) {
            ++state.stats.draw_calls;
        }

        return;
    }
#endif
    const renderer::RasterBuffer geometry[]{
        {m_sphere_buffer, m_visible_spheres.size() * sizeof(Sphere)},
        {m_sphere_indices, kSphereVertices * sizeof(unsigned)}
    };
    renderer::raster_pass(
        "probe sphere overlay",
        state.target,
        {geometry, {}, renderer::ColourAttachments::ColourDepthRead, true},
        [&] {
            glDrawElementsInstanced(
                GL_TRIANGLES,
                kSphereVertices,
                GL_UNSIGNED_INT,
                nullptr,
                static_cast<GLsizei>(m_visible_spheres.size())
            );
        }
    );
    ++state.stats.draw_calls;
    state.stats.triangles += m_visible_spheres.size() * (kSphereVertices / 3);
}

void ProbeLighting::release() {
    cancel_load();
    m_environment.release();
    m_load_error.clear();
    m_volume_bounds.release();
    m_containing_regions.clear();
    m_volume_bounds_failed = false;
    m_medial_axis.release();
    show_medial_axis = false;
    m_area_lights.release();
    show_area_lights = false;
    show_environment_probes = false;
    m_sunlight_scale = {1, 1, 1};
    m_directional_light_gains.reset();
    m_sunlight_direction.reset();
    runtime_sunlight_direction.reset();
    m_terrain_vertex_albedo = 0;
    m_look_uniforms.clear();
    m_sphere_culling.release();
    m_sphere_gpu_attempted = false;
    m_sphere_indirect = false;
    m_sphere_shader.release();
    release_spheres();
    release_atlas();
}

void ProbeLighting::release_spheres() {
    // Release the sphere geometry.
    if (m_sphere_vao) {
        glDeleteVertexArrays(1, &m_sphere_vao);
    }

    // Release the sphere vertices.
    if (m_sphere_buffer) {
        glDeleteBuffers(1, &m_sphere_buffer);
    }

    // Release the sphere indices.
    if (m_sphere_indices) {
        glDeleteBuffers(1, &m_sphere_indices);
    }

    m_sphere_vao = m_sphere_buffer = m_sphere_indices = 0;
    m_spheres.clear();
    m_valid_spheres = 0;
    m_visible_spheres.clear();
    show_spheres = false;
    environment_spheres = false;
    sphere_xray = false;
    all_volume_bounds = false;
}

}  // namespace openrac::lighting
