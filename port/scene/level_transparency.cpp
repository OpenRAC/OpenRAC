// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Maps repaired transparent winding back to the renderer's primitive offsets.
// Implements part of LevelScene (level_renderer.h).
#include <algorithm>

#include "renderer/gl/gl.h"
#include "scene/level_renderer.h"
#include "scene/mesh_winding.h"

namespace openrac::scene {
using namespace openrac::gl;

void LevelScene::prepare_transparent_winding(const LevelData& level) {
    m_repaired_winding.resize(m_models.size());
    const bool authored = m_lighting && m_lighting->enhanced_materials_enabled();

    // Every layer from terrain up may hold see-through groups.
    for (std::size_t layer = static_cast<std::size_t>(Layer::Terrain); layer < kLayerCount;
         ++layer) {
        // Each model's winding is checked once, by the first group that uses it.
        for (const auto& group : m_groups[layer]) {
            // A group naming a model the level does not have has nothing to repair.
            if (group.model >= level.models.size()) {
                continue;
            }

            auto& repair = m_repaired_winding[group.model];

            // A model another group already checked keeps its first result.
            if (repair.checked) {
                continue;
            }

            const auto& materials = m_classic_materials[group.model];

            // Only alpha blended (blend 1 and 3), cutout or authored glass shows its back faces.
            if (group.blend != 1 && group.blend != 3 && !materials.cutout
                && !(authored && std::ranges::any_of(materials.slots, [&](int slot) {
                         return m_lighting->material_glass(group.model, slot);
                     }))) {
                continue;
            }

            repair.checked = true;
            const auto& input = level.models[group.model].primitives;
            const auto& output = m_models[group.model].primitives;

            // The repair maps uploaded primitives one to one; a model that differs is left alone.
            if (input.empty() || input.size() != output.size()) {
                continue;
            }

            std::vector<std::uint32_t> indices;
            std::size_t first = output.front().first_index, end = first;
            bool valid = true;

            // Gather the level's indices of each primitive into one list for the repair.
            for (std::size_t i = 0; i < input.size(); ++i) {
                const auto& source = input[i];
                const auto& destination = output[i];
                const auto source_end = std::size_t(source.first_index) + source.index_count;

                // A part not made of whole triangles, resized, or past the level stops the repair.
                if (source.index_count % 3 != 0 || source.index_count != destination.index_count
                    || source_end > level.indices.size()) {
                    valid = false;
                    break;
                }

                indices.insert(
                    indices.end(),
                    level.indices.begin() + source.first_index,
                    level.indices.begin() + static_cast<std::ptrdiff_t>(source_end)
                );
                first = std::min(first, std::size_t(destination.first_index));
                end = std::max(end, std::size_t(destination.first_index) + destination.index_count);
            }

            const auto base = buffers_of(group.model).first_vertex;

            // Skip indices below the model's first vertex, and meshes the repair could not fix.
            if (!valid || std::ranges::any_of(indices, [&](std::uint32_t i) { return i < base; })
                || !repair_mesh_winding(level.vertices, indices)) {
                continue;
            }

            // Preserve the rendered primitive offsets, including chunk-local vertex numbering.
            std::vector<std::uint32_t> repaired(end - first);
            std::size_t offset = 0;

            // Copy the repaired indices back primitive by primitive, at their rendered offsets.
            for (const auto& primitive : output) {
                auto at = repaired.begin() + (primitive.first_index - first);

                // Indices go back relative to the model's first vertex, as the draw expects.
                for (std::size_t i = 0; i < primitive.index_count; ++i) {
                    at[i] = static_cast<std::uint32_t>(indices[offset++] - base);
                }
            }

            repair.first_index = static_cast<std::uint32_t>(first);
            repair.bytes = repaired.size() * sizeof(std::uint32_t);
            glGenBuffers(1, &repair.buffer);
            glBindBuffer(GL_ARRAY_BUFFER, repair.buffer);
            glBufferData(
                GL_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(repair.bytes),
                repaired.data(),
                GL_STATIC_DRAW
            );
            glBindBuffer(GL_ARRAY_BUFFER, 0);
        }
    }
}

}  // namespace openrac::scene
