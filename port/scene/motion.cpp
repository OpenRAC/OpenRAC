// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LevelScene's velocity draw, part of level_renderer.h. It reuses uploaded geometry and alpha
// masks, including live joint palettes.
#include <algorithm>
#include <limits>
#include <stdexcept>

#include "common/stats.h"
#include "renderer/frame/colour_graph.h"
#include "renderer/gl/gl.h"
#include "scene/level_lighting.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"

namespace openrac::scene {
using namespace openrac::gl;

bool LevelScene::motion_instance_visible(
    const Instance& instance, const renderer::Mat4& raster
) const {
    if (instance.model >= m_models.size()) {
        return false;
    }
    // UI objects bypass the scene's world-space visibility tests.
    if (instance.moby_light[3] > 1.5f) {
        return true;
    }
    const auto bounds = instance_bounds(
        m_models[instance.model],
        instance_data(instance),
        instance.world_sphere,
        moby_sphere_culling_off(),
        instance.floats_on_water
    );
    return !bounds.valid
           || !render_detail::outside(
               render_detail::frustum_sides(raster), bounds.low, bounds.high
           );
}

void LevelScene::draw_motion(
    const renderer::Shader& shader,
    std::span<const MotionInstance> instances,
    const MotionView& view,
    renderer::TexturePool& textures,
    MotionSubmission submission
) {
    bind_motion_view(shader, view);
    GLint texels = 0;

    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &texels);
    // Nine RGBA texels hold a pose; an oversized input retains the individual path.
    const bool batched = submission == MotionSubmission::Batched
                         && instances.size() <= static_cast<std::size_t>(std::max(texels, 0) / 9);
    glUniform1i(shader.uniform("motion_instances"), batched ? 1 : 0);

    // Pack once rather than updating pose uniforms before every draw.
    if (batched) {
        prepare_motion_batches(instances);
        m_motion_records
            .upload(m_motion_words.data(), renderer::world::RecordBuffer::Format::Rgba32ui, true);
    }

    m_motion_records.bind(3);
    glActiveTexture(GL_TEXTURE0);

    // Prime descriptor-safe deformation inputs; each group still selects its own enable flag before
    // drawing.
    if (m_lighting) {
        m_lighting->bind_deformation(shader, false);
    }

    // Material alpha textures bind per draw; shared capture must not retain the previous depth sampler.
    glBindTexture(GL_TEXTURE_2D, 0);
    const auto reads = renderer::graphics_shader_reads("object motion inputs");

    // The bound inputs could not be ordered before these draws; that is a hard error.
    if (!reads) {
        throw std::runtime_error(reads.error().message);
    }

    // A zero-to-one depth buffer needs the raster matrix clipped the same way.
    if (view.raster_zero_to_one) {
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    }

    // Both paths share the same textures, pose history and coverage shader.
    if (batched) {
        draw_motion_batches(shader, textures);
    } else {
        // Only opaque coverage overwrites camera motion; translucent effects use the reactive mask.
        for (const auto& instance : instances) {
            draw_motion_instance(shader, instance, textures);
        }
    }

    // Put the clip range back for the draws after this one.
    if (view.raster_zero_to_one) {
        glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    }

    glBindVertexArray(0);
}

void LevelScene::bind_motion_view(const renderer::Shader& shader, const MotionView& view) {
    shader.use();

    // Without a lighting hook there are no surface layers; layer 0 is the plain surface.
    if (m_lighting) {
        m_lighting->bind_surface_layer(shader, 0);
    }

    glUniformMatrix4fv(shader.uniform("raster"), 1, GL_FALSE, view.raster.data());
    glUniformMatrix4fv(shader.uniform("current_view"), 1, GL_FALSE, view.current.data());
    glUniformMatrix4fv(shader.uniform("previous_view"), 1, GL_FALSE, view.previous.data());
    glUniform2f(
        shader.uniform("render_size"),
        static_cast<float>(view.size[0]),
        static_cast<float>(view.size[1])
    );
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, m_palette);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, view.previous_palette);
    glActiveTexture(GL_TEXTURE0);

    // Even the individual shader branch needs a valid descriptor for its unused record sampler.
    if (!m_motion_records_ready) {
        m_motion_records.upload({}, renderer::world::RecordBuffer::Format::Rgba32ui, true);
        m_motion_records_ready = true;
    }
}

void LevelScene::prepare_motion_batches(std::span<const MotionInstance> instances) {
    const auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];
    constexpr unsigned kMissing = std::numeric_limits<unsigned>::max();

    m_motion_groups.assign(m_models.size(), kMissing);
    m_motion_batches.clear();
    m_motion_ranges.resize(m_models.size());
    std::vector<bool> prepared(m_models.size());
    m_motion_words.data().clear();

    // Keep the first geometry VAO for each model, matching individual-draw lookup.
    for (std::size_t n = 0; n < groups.size(); ++n) {
        const std::uint32_t model = groups[n].model;

        // A model drawn by several groups keeps its first one.
        if (model < m_motion_groups.size() && m_motion_groups[model] == kMissing) {
            m_motion_groups[model] = static_cast<unsigned>(n);
        }
    }

    // Group the instances into batches of one model each, in the order they came.
    for (const auto& instance : instances) {
        // Missing and invisible objects never own opaque depth.
        if (instance.model >= m_motion_groups.size() || instance.alpha <= 0
            || m_motion_groups[instance.model] == kMissing) {
            continue;
        }

        if (!prepared[instance.model]) {
            prepare_motion_ranges(instance.model);
            prepared[instance.model] = true;
        }
        const auto& ranges = m_motion_ranges[instance.model];
        if (ranges.empty()) {
            continue;
        }
        // Models with several coverage runs retain instance-major order, including depth ties.
        if (m_motion_batches.empty() || m_motion_batches.back().model != instance.model
            || m_motion_batches.back().floats_on_water != instance.floats_on_water
            || ranges.size() != 1 || ranges.front().layers != 0) {
            m_motion_batches.push_back(
                {instance.model,
                 m_motion_groups[instance.model],
                 static_cast<int>(m_motion_words.size() / 36),
                 0,
                 instance.floats_on_water}
            );
        }

        ++m_motion_batches.back().count;
        // Two matrices plus palettes, opacity and the reactive/glow bits occupy 36 words.
        m_motion_words.mat(instance.current)
            .mat(instance.previous)
            .f({static_cast<float>(instance.palettes[0]),
                static_cast<float>(instance.palettes[1]),
                instance.alpha})
            .u((instance.reactive ? 1u : 0u) | (instance.exclude_glow ? 2u : 0u));
    }

    const std::size_t instance_count = m_motion_words.size() / 36;

    stats::gauge("FSR motion instances", static_cast<double>(instance_count));
    stats::gauge("FSR motion batches", static_cast<double>(m_motion_batches.size()));
}

void LevelScene::prepare_motion_ranges(std::uint32_t model) {
    auto& ranges = m_motion_ranges[model];
    ranges.clear();
    for (const auto& primitive : m_models[model].primitives) {
        const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];
        if (!primitive.index_count || material.blend || material.metal) {
            continue;
        }
        const int layers =
            m_lighting
                ? m_lighting->surface_layers(model, primitive.first_index, primitive.index_count)
                : 0;
        const bool opaque = material.image < 0 || m_motion_opaque_images[material.image];
        const auto texture =
            opaque ? m_white : m_textures[static_cast<std::size_t>(material.image)];
        const float alpha = material.colour[3];
        // Motion only samples image alpha. Adjacent runs with identical masks and alpha can draw
        // together; surface-layer draws keep their exact original range and order.
        if (!ranges.empty() && ranges.back().layers == 0 && layers == 0
            && ranges.back().first + ranges.back().count == primitive.first_index
            && ranges.back().texture == texture && ranges.back().alpha == alpha) {
            ranges.back().count += primitive.index_count;
        } else {
            ranges.push_back(
                {primitive.first_index, primitive.index_count, texture, alpha, layers}
            );
        }
    }
}

void LevelScene::draw_motion_batches(
    const renderer::Shader& shader, renderer::TexturePool& textures
) {
    const auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];

    // Stable consecutive runs leave cross-model and multi-material depth ties in their original order.
    for (const auto& batch : m_motion_batches) {
        glBindVertexArray(groups[batch.group].vao);
        glUniform1i(shader.uniform("motion_first"), batch.first);
        draw_motion_materials(
            shader, batch.model, textures, batch.count, batch.floats_on_water, true
        );
    }
}

void LevelScene::draw_motion_instance(
    const renderer::Shader& shader, const MotionInstance& instance, renderer::TexturePool& textures
) {
    const auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];

    const auto group = std::find_if(groups.begin(), groups.end(), [&](const Group& candidate) {
        return candidate.model == instance.model;
    });

    // Missing models and invisible instances cannot contribute a velocity surface.
    if (group == groups.end() || instance.model >= m_models.size() || instance.alpha <= 0) {
        return;
    }

    glBindVertexArray(group->vao);
    glUniformMatrix4fv(shader.uniform("current_model"), 1, GL_FALSE, instance.current.data());
    glUniformMatrix4fv(shader.uniform("previous_model"), 1, GL_FALSE, instance.previous.data());
    glUniform2f(
        shader.uniform("palettes"),
        static_cast<float>(instance.palettes[0]),
        static_cast<float>(instance.palettes[1])
    );
    glUniform1f(shader.uniform("instance_alpha"), instance.alpha);
    glUniform1f(shader.uniform("reactive"), instance.reactive ? 1.0f : 0.0f);
    glUniform1i(shader.uniform("exclude_glow"), instance.exclude_glow ? 1 : 0);
    draw_motion_materials(shader, instance.model, textures, 1, instance.floats_on_water);
}

void LevelScene::draw_motion_materials(
    const renderer::Shader& shader,
    std::uint32_t model,
    renderer::TexturePool& textures,
    int instances,
    bool floats_on_water,
    bool batched
) {
    // The lighting hook binds the water float and the model's deformation inputs.
    if (m_lighting) {
        m_lighting->bind_deformation(shader, floats_on_water);
        m_lighting->bind_moby_model(shader, model);
    }

    const auto draw_range = [&](const MotionRange& range) {
        glBindTexture(GL_TEXTURE_2D, textures.gl_texture(range.texture));
        glUniform1f(shader.uniform("material_alpha"), range.alpha);
        // Indices are byte offsets into the VAO's element buffer, as required by GL.
        // Single-instance submissions keep the original reference command.
        const auto draw = [&] {
            // One instance takes the plain draw; more take the instanced one.
            if (instances == 1) {
                glDrawElements(
                    GL_TRIANGLES,
                    static_cast<int>(range.count),
                    GL_UNSIGNED_INT,
                    // NOLINTNEXTLINE(performance-no-int-to-ptr): GL requires pointer-valued buffer offsets.
                    reinterpret_cast<const void*>(range.first * sizeof(std::uint32_t))
                );
            } else {
                glDrawElementsInstanced(
                    GL_TRIANGLES,
                    static_cast<int>(range.count),
                    GL_UNSIGNED_INT,
                    // NOLINTNEXTLINE(performance-no-int-to-ptr): GL requires pointer-valued buffer offsets.
                    reinterpret_cast<const void*>(range.first * sizeof(std::uint32_t)),
                    instances
                );
            }
        };
        draw();
        // Each extra surface layer the hook gives this run draws the run again.
        for (int layer = 1; layer <= range.layers; ++layer) {
            m_lighting->bind_surface_layer(shader, layer);
            draw();
        }

        // Put layer 0 back for the next run.
        if (range.layers > 0) {
            m_lighting->bind_surface_layer(shader, 0);
        }
    };

    if (batched) {
        for (const auto& range : m_motion_ranges[model]) {
            draw_range(range);
        }
        return;
    }

    // The individual reference uses each original material in its original order.
    for (const auto& primitive : m_models[model].primitives) {
        const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];
        if (material.blend || material.metal) {
            continue;
        }
        const auto texture =
            material.image < 0 ? m_white : m_textures[static_cast<std::size_t>(material.image)];
        const int layers =
            m_lighting
                ? m_lighting->surface_layers(model, primitive.first_index, primitive.index_count)
                : 0;
        draw_range(
            {primitive.first_index, primitive.index_count, texture, material.colour[3], layers}
        );
    }
}
}  // namespace openrac::scene
