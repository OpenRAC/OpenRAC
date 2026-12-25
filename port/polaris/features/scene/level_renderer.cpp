// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level renderer (level_renderer.h): the floating objects' anchors, the fog and the shaders'
// changes for a mod. LevelScene's upload, release, culling and draws are in the other level_*,
// sky_* and shadow_* files.

#include "polaris/features/scene/level_renderer.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <optional>

#include "common/stats.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/terrain_morph_shader.h"
#include "polaris/features/world/fog.h"

namespace openrac::scene {

void LevelScene::floating_anchors(
    std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors
) const {
    anchors.clear();

    // Floating anchors come from the groups of every layer.
    for (const auto& layer : m_groups) {
        // Each group is one class's instances; only some of them float.
        for (const auto& group : layer) {
            // A group that does not float on water gives no anchors.
            if (group.floats_on_water) {
                add_floating_anchors(group, anchors);
            }
        }
    }
}

void LevelScene::add_floating_anchors(
    const DrawGroup& group, std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors
) {
    // An instance's anchor is the translation part of its matrix, with the group's floating id.
    for (std::size_t i = 0; i < group.cpu_instances.size(); ++i) {
        const auto& instance = group.cpu_instances[i];
        const renderer::Vec3 anchor{instance.matrix[12], instance.matrix[13], instance.matrix[14]};

        // A matrix with a non-finite translation has no place to float, so it is left out.
        if (std::isfinite(anchor[0]) && std::isfinite(anchor[1]) && std::isfinite(anchor[2])) {
            anchors.emplace_back(anchor, group.floating_ids[i]);
        }
    }
}

using namespace render_detail;

std::string LevelScene::deformation_vertex(std::string source) const {
    if (renderer::enhanced_rendering_available()
        && source.find("OPENRAC_TERRAIN_MORPH") != std::string::npos) {
        source = terrain_morph_vertex(std::move(source));
    }

    return m_lighting ? m_lighting->mesh_vertex(std::move(source)) : source;
}

std::string LevelScene::motion_fragment(std::string source) const {
    return m_lighting ? m_lighting->motion_fragment(std::move(source)) : source;
}

bool LevelScene::deformation_active() const {
    return m_lighting && m_lighting->deformation_active();
}

// ---- Instance groups ----

// ---- World drawing ----

void LevelScene::draw_mobys(
    const std::vector<Instance>& instances,
    const renderer::FrameInput& input,
    renderer::RenderState& state
) {
    auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];
    auto& idle = m_idle[static_cast<std::size_t>(Layer::Mobys)];
    std::vector<DrawGroup> own;

    own.swap(groups);
    std::vector<Instance> with_depth;

    build_groups(Layer::Mobys, with_fade_depth(instances, with_depth), true);
    draw_layer(Layer::Mobys, input, state, "menu mobys", false);
    idle.insert(
        idle.end(), std::make_move_iterator(groups.begin()), std::make_move_iterator(groups.end())
    );
    groups.swap(own);
}

void LevelScene::set_fog(
    const std::array<float, 3>& colour, float near_depth, float far_depth, float near_f, float far_f
) {
    // UpdateViewContext's terms, clamped as the programs clamp them (polaris/features/world/fog.h). Equal
    // depths or a fog that fogs nothing (far F 255) leave it off.
    const auto params = renderer::world::scene_fog_params(near_depth, far_depth, near_f, far_f);

    // A fog that is off keeps its colour, with 0 in alpha to say so.
    if (!params) {
        m_fog_colour = {colour[0], colour[1], colour[2], 0.0f};
        return;
    }

    m_fog_colour = {colour[0], colour[1], colour[2], 1.0f};
    m_fog_params = *params;
}

void LevelScene::set_review_fog(std::optional<renderer::world::WorldFog> fog) {
    m_review_fog.reset();

    if (fog) {
        const auto line = renderer::world::scene_fog_params(
            fog->near_dist, fog->far_dist, fog->near_intensity, fog->far_intensity
        );
        m_review_fog = FogUniforms{
            {fog->colour[0] / 255.f,
             fog->colour[1] / 255.f,
             fog->colour[2] / 255.f,
             line ? 1.f : 0.f},
            line.value_or(std::array{0.f, 255.f, 255.f, 255.f})
        };
    }
}

FogUniforms LevelScene::visible_fog() const {
    return m_review_fog.value_or(FogUniforms{m_fog_colour, m_fog_params});
}

bool LevelScene::batches_opaque_colour() const {
    static const bool& off = stats::probe(
        "OPENRAC_OPAQUE_COLOUR_BATCH_OFF", "Reference: opaque colour in per-layer order"
    );
    return !off && m_colour_opaque.id() && gpu_driven() && vk::gpu_materials_active();
}

bool LevelScene::colour_blend_barrier(Layer layer) const {
    // Mobys may have glow, effects or metal passes. Static cutout materials
    // also draw their translucent texels after their opaque texels.
    if (layer == Layer::Mobys) {
        return true;
    }

    // A static group needs the barrier when it draws a cutout, metal, blended or glass material.
    for (const auto& group : m_groups[static_cast<std::size_t>(layer)]) {
        // A group with no instances draws nothing.
        if (!group.count) {
            continue;
        }

        // Check each primitive's material.
        for (const auto& primitive : m_models[group.model].primitives) {
            const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

            // Cutout, metal, blended and glass materials draw again after the opaque texels.
            if (material.cutout || material.metal || group.blend
                || (m_lighting
                    && m_lighting
                           ->material_glass(material_model(group.model), primitive.material))) {
                return true;
            }
        }
    }

    return false;
}

namespace {

// Returns the rotation by `angle` radians about the unit axis (`x`, `y`, `z`).
Mat4 axis_rotation(float x, float y, float z, float angle) {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    const float t = 1.0f - c;
    Mat4 rotation = renderer::identity();

    rotation[0] = c + x * x * t;
    rotation[4] = x * y * t - z * s;
    rotation[8] = x * z * t + y * s;
    rotation[1] = y * x * t + z * s;
    rotation[5] = c + y * y * t;
    rotation[9] = y * z * t - x * s;
    rotation[2] = z * x * t - y * s;
    rotation[6] = z * y * t + x * s;
    rotation[10] = c + z * z * t;

    return rotation;
}

}  // namespace

std::vector<Instance> LevelScene::animated_instances(double seconds) const {
    std::vector<Instance> result = m_animated_base;

    // A time that is not finite leaves every instance where it was loaded.
    if (!std::isfinite(seconds)) {
        return result;
    }

    constexpr double kTau = 6.2831853071795864769;

    // Each spin turns its instance about its axis, and may move it back and forth too.
    for (const SpinAnimation& spin : m_spins) {
        // A spin whose instance is out of range is skipped.
        if (spin.instance >= result.size()) {
            continue;
        }

        const double angle = std::remainder(
            static_cast<double>(spin.radians_per_second) * seconds + spin.phase, kTau
        );
        const Mat4 rotation =
            axis_rotation(spin.axis[0], spin.axis[1], spin.axis[2], static_cast<float>(angle));
        const Mat4& base = m_animated_base[spin.instance].matrix;
        // The editor-authored axis is in world coordinates. Rotate the basis around the
        // instance's origin while leaving its translation intact.
        Mat4 spun = renderer::multiply(rotation, base);

        spun[12] = base[12];
        spun[13] = base[13];
        spun[14] = base[14];

        // A spin with a move distance also slides the instance along its move axis, as a sine of
        // time.
        if (spin.move_distance != 0.0f) {
            const double move_angle = std::remainder(
                static_cast<double>(spin.move_radians_per_second) * seconds + spin.move_phase, kTau
            );
            const float offset = spin.move_distance * std::sin(static_cast<float>(move_angle));

            // Add the offset to the translation, axis by axis.
            for (std::size_t axis = 0; axis < 3; ++axis) {
                spun[12 + axis] += spin.move_axis[axis] * offset;
            }
        }

        result[spin.instance].matrix = spun;
    }

    return result;
}

}  // namespace openrac::scene
