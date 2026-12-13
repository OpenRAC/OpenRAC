// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Water floats (water_float.h): the GPU poses of objects that ride on the water, and the bindings
// that move their vertices.

#include "enhanced/renderer/water_float.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "common/log.h"
#include "enhanced/renderer/shader_recipe_sources.h"
#include "enhanced/renderer/water.h"
#include "enhanced/renderer/water_graph.h"
#include "enhanced/viewer/shader_sources.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/gl_world.h"
#include "scene/level_renderer.h"

namespace openrac::enhanced {
using namespace gl;

namespace {
// Environment selection uses 21-23 and atmospheric transport uses 24.
constexpr unsigned kPoseUnit = 25;
}  // namespace

WaterFloat::~WaterFloat() {
    release();
}

std::string WaterFloat::vertex_source(std::string source) {
    return lighting::shader_sources::water_vertex(
        std::move(source), lighting::shader_sources::runtime_options()
    );
}

void WaterFloat::load() {
    release();

    // Water floats are only on the Vulkan renderer with enhanced rendering.
    if (!is_vulkan() || !enhanced_rendering_available()) {
        return;
    }

    const std::array<float, 4> zero{};

    glGenBuffers(1, &m_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, m_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(zero), zero.data(), GL_STATIC_DRAW);
    glGenTextures(1, &m_bodies);
    glActiveTexture(GL_TEXTURE0 + 18);
    glBindTexture(renderer::world::gl::GL_TEXTURE_BUFFER, m_bodies);
    glTexBuffer(renderer::world::gl::GL_TEXTURE_BUFFER, renderer::world::gl::GL_RGBA32F, m_buffer);
    glGenTextures(1, &m_map);
    glActiveTexture(GL_TEXTURE0 + 19);
    glBindTexture(GL_TEXTURE_2D, m_map);
    glTexImage2D(
        GL_TEXTURE_2D, 0, renderer::world::gl::GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT, zero.data()
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glActiveTexture(GL_TEXTURE0);
    const auto source = recipe_sources::water_float();
    std::string error;

    // A failed build leaves floats off.
    if (!m_filter.build_compute("water attachment momentum", source, error)) {
        log::warn("{}", error);
        return;
    }

    glGenBuffers(1, &m_anchor_buffer);
    glGenBuffers(2, m_pose_buffers);
    glGenTextures(2, m_pose_textures);

    // Two pose buffers alternate between frames.
    for (unsigned i = 0; i < 2; ++i) {
        glBindBuffer(GL_ARRAY_BUFFER, m_pose_buffers[i]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(zero), zero.data(), GL_DYNAMIC_DRAW);
        glActiveTexture(GL_TEXTURE0 + kPoseUnit);
        glBindTexture(renderer::world::gl::GL_TEXTURE_BUFFER, m_pose_textures[i]);
        glTexBuffer(
            renderer::world::gl::GL_TEXTURE_BUFFER,
            renderer::world::gl::GL_RGBA32F,
            m_pose_buffers[i]
        );
    }

    glActiveTexture(GL_TEXTURE0);
}

void WaterFloat::prepare(const renderer::FrameInput& input, const scene::LevelScene* scene) {
    const float momentum =
        std::isfinite(input.lily_momentum) ? std::clamp(input.lily_momentum, 0.f, 1.f) : .25f;

    // One update per frame and setting.
    if (m_frame == input.frame && m_seconds == input.seconds && m_requested == input.enhanced_water
        && m_momentum == momentum) {
        return;
    }

    // Follow the water simulation's game clock (its ticks), including pauses and slow motion.
    const bool reset =
        m_seconds < 0 || input.frame < m_frame || input.frame - m_frame > 15 || !m_requested;
    const double dt = reset || water_debug_settings().paused
                          ? 0.
                          : double(input.frame - m_frame) / input.tick_rate;
    m_frame = input.frame;
    m_seconds = input.seconds;
    m_requested = input.enhanced_water;
    m_momentum = momentum;
    m_bound_shaders.clear();
    prepare_water_deformation(input);
    m_pose_count = 0;

    // Without a scene or water, no object floats.
    if (!scene || !m_filter.id() || !input.enhanced_water || !water_available()) {
        m_previous.clear();
        m_previous_ids.clear();
        return;
    }

    collect_anchors(*scene);
    add_records(reset);

    // Records go to the filter when there are any.
    if (!m_records.empty()) {
        run_filter(momentum, dt);
    }

    remember_anchors();
}

void WaterFloat::collect_anchors(const scene::LevelScene& scene) {
    scene.floating_anchors(m_anchors);
    std::sort(m_anchors.begin(), m_anchors.end());
    m_anchors.erase(
        std::unique(
            m_anchors.begin(),
            m_anchors.end(),
            [](const auto& a, const auto& b) { return a.first == b.first; }
        ),
        m_anchors.end()
    );
}

float WaterFloat::previous_index(const std::pair<renderer::Vec3, std::uint64_t>& attachment) const {
    const auto& [anchor, identity] = attachment;

    // An identity is matched by its id within a short distance.
    if (identity) {
        // The identity was there last frame.
        if (const auto previous = m_previous_ids.find(identity); previous != m_previous_ids.end()) {
            const auto& old = m_previous[previous->second].first;
            float distance_squared = 0;

            // Squared distance moved since then.
            for (unsigned axis = 0; axis < 3; ++axis) {
                distance_squared += (anchor[axis] - old[axis]) * (anchor[axis] - old[axis]);
            }

            // Preserve native lily drift, but never drag a pose across a teleport.
            if (distance_squared < 4) {
                return float(previous->second);
            }
        }
    } else {
        const auto previous = std::lower_bound(m_previous.begin(), m_previous.end(), attachment);

        // An anchor without an id is matched by its position.
        if (previous != m_previous.end() && *previous == attachment) {
            return float(previous - m_previous.begin());
        }
    }

    return -1;
}

void WaterFloat::add_records(bool reset) {
    m_records.clear();

    // Find each anchor's pose from the last frame.
    for (const auto& attachment : m_anchors) {
        const auto& anchor = attachment.first;
        // After a reset every float starts afresh.
        const float index = reset ? -1 : previous_index(attachment);

        m_records.push_back({anchor[0], anchor[1], anchor[2], index});
    }
}

void WaterFloat::run_filter(float momentum, double dt) {
    m_filter.use();
    bind_maps(m_filter);
    glUniform1i(m_filter.uniform("previous_poses"), kPoseUnit);
    glActiveTexture(GL_TEXTURE0 + kPoseUnit);
    glBindTexture(renderer::world::gl::GL_TEXTURE_BUFFER, m_pose_textures[m_current]);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_anchor_buffer);
    glBufferData(
        GL_SHADER_STORAGE_BUFFER,
        GLsizeiptr(m_records.size() * sizeof(m_records[0])),
        m_records.data(),
        GL_STREAM_DRAW
    );
    m_current = 1 - m_current;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_pose_buffers[m_current]);
    glBufferData(
        GL_SHADER_STORAGE_BUFFER,
        GLsizeiptr(m_records.size() * 8 * sizeof(float)),
        nullptr,
        GL_DYNAMIC_DRAW
    );
    m_pose_count = int(m_records.size());
    glUniform1i(m_filter.uniform("attachment_count"), m_pose_count);
    // Exponential lerp gives the same response at different display rates.
    // Height catches up faster than tilt; rebuild the rotation from the unit normal.
    glUniform2f(
        m_filter.uniform("response"),
        momentum > 0 ? float(-std::expm1(-1.5 * dt / momentum)) : 1.f,
        momentum > 0 ? float(-std::expm1(-dt / momentum)) : 1.f
    );
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, m_anchor_buffer);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, m_pose_buffers[m_current]);
    const std::array uses{
        WaterBufferUse{
            m_anchor_buffer, m_records.size() * sizeof(m_records[0]), renderer::graph::Access::Read
        },
        WaterBufferUse{
            m_pose_buffers[m_current],
            m_records.size() * 8 * sizeof(float),
            renderer::graph::Access::Write
        }
    };
    // Reflected reads retain the previous poses and the shared wave maps until the new poses are ready.
    const auto result = water_compute_pass("water floating poses", uses, [&] {
        glDispatchCompute(unsigned((m_records.size() + 63) / 64), 1, 1);
    });

    // A failed graph run is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    glActiveTexture(GL_TEXTURE0);
}

void WaterFloat::remember_anchors() {
    m_previous = m_anchors;
    m_previous_ids.clear();

    // Index the anchors by identity for the next frame.
    for (std::size_t i = 0; i < m_previous.size(); ++i) {
        // Only anchors with an identity are indexed.
        if (m_previous[i].second) {
            m_previous_ids.emplace(m_previous[i].second, i);
        }
    }
}

void WaterFloat::bind(const renderer::Shader& shader, bool enabled) const {
    // Programs without floats need no binding.
    if (shader.uniform("water_float_enabled") < 0 || !m_buffer) {
        return;
    }

    // Shared maps and phase are constant within one displayed frame; only the group flag changes.
    if (std::ranges::find(m_bound_shaders, shader.id()) == m_bound_shaders.end()) {
        m_bound_shaders.push_back(shader.id());
        bind_maps(shader);
        glUniform1i(shader.uniform("water_float_poses"), kPoseUnit);
        glUniform1i(shader.uniform("water_float_count"), m_pose_count);
        glActiveTexture(GL_TEXTURE0 + kPoseUnit);
        glBindTexture(
            renderer::world::gl::GL_TEXTURE_BUFFER,
            m_pose_textures[m_current] ? m_pose_textures[m_current] : m_bodies
        );

        glActiveTexture(GL_TEXTURE0);
    }

    glUniform1i(shader.uniform("water_float_enabled"), enabled && water_available() ? 1 : 0);
}

void WaterFloat::bind_maps(const renderer::Shader& shader) const {
    glUniform1i(shader.uniform("water_bodies"), 18);
    glUniform1i(shader.uniform("water_coast_map"), 19);
    glUniform1i(shader.uniform("water_wave_map"), 20);
    // Vulkan validates unused branches too; dry levels still require valid descriptors.
    glActiveTexture(GL_TEXTURE0 + 18);
    glBindTexture(renderer::world::gl::GL_TEXTURE_BUFFER, m_bodies);

    // Both map slots take the same map.
    for (const unsigned unit : {19u, 20u}) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, m_map);
    }

    glUniform1i(shader.uniform("water_body_count"), 0);
    bind_water_deformation(shader);
}

void WaterFloat::release() {
    m_filter.release();

    // Release the anchors.
    if (m_anchor_buffer) {
        glDeleteBuffers(1, &m_anchor_buffer);
    }

    // Release both pose sets.
    for (unsigned i = 0; i < 2; ++i) {
        // Release the pose buffer.
        if (m_pose_buffers[i]) {
            glDeleteBuffers(1, &m_pose_buffers[i]);
        }

        // Release its texture view.
        if (m_pose_textures[i]) {
            glDeleteTextures(1, &m_pose_textures[i]);
        }

        m_pose_buffers[i] = m_pose_textures[i] = 0;
    }

    m_anchor_buffer = m_current = 0;
    m_pose_count = 0;
    m_anchors.clear();
    m_previous.clear();
    m_previous_ids.clear();
    m_records.clear();

    // Release the bodies.
    if (m_bodies) {
        glDeleteTextures(1, &m_bodies);
    }

    // Release the map.
    if (m_map) {
        glDeleteTextures(1, &m_map);
    }

    // Release the buffer.
    if (m_buffer) {
        glDeleteBuffers(1, &m_buffer);
    }

    m_buffer = m_bodies = m_map = 0;
    m_bound_shaders.clear();
    m_frame = ~std::uint64_t{0};
    m_requested = false;
    m_momentum = -1;
    m_seconds = -1;
}
}  // namespace openrac::enhanced
