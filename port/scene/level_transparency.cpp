// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Maps repaired transparent winding back to the renderer's primitive offsets.
#include <algorithm>

#include "renderer/gl/gl.h"
#include "scene/level_renderer.h"
#include "scene/mesh_winding.h"

namespace openrac::scene {
using namespace openrac::gl;

void LevelScene::prepare_transparent_winding(const LevelData& level) {
    m_repaired_winding.resize(m_models.size());
    const bool authored = m_lighting && m_lighting->enhanced_materials_enabled();

    for (std::size_t layer = static_cast<std::size_t>(Layer::Terrain); layer < kLayerCount;
         ++layer) {
        for (const auto& group : m_groups[layer]) {
            if (group.model >= level.models.size()) {
                continue;
            }

            auto& repair = m_repaired_winding[group.model];

            if (repair.checked) {
                continue;
            }

            const auto& materials = m_classic_materials[group.model];

            if (group.blend != 1 && group.blend != 3 && !materials.cutout
                && !(authored && std::ranges::any_of(materials.slots, [&](int slot) {
                         return m_lighting->material_glass(group.model, slot);
                     }))) {
                continue;
            }

            repair.checked = true;
            const auto& input = level.models[group.model].primitives;
            const auto& output = m_models[group.model].primitives;

            if (input.empty() || input.size() != output.size()) {
                continue;
            }

            std::vector<std::uint32_t> indices;
            std::size_t first = output.front().first_index, end = first;
            bool valid = true;

            for (std::size_t i = 0; i < input.size(); ++i) {
                const auto& source = input[i];
                const auto& destination = output[i];
                const auto source_end = std::size_t(source.first_index) + source.index_count;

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

            if (!valid || std::ranges::any_of(indices, [&](std::uint32_t i) { return i < base; })
                || !repair_mesh_winding(level.vertices, indices)) {
                continue;
            }

            // Preserve the rendered primitive offsets, including chunk-local vertex numbering.
            std::vector<std::uint32_t> repaired(end - first);
            std::size_t offset = 0;

            for (const auto& primitive : output) {
                auto at = repaired.begin() + (primitive.first_index - first);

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
