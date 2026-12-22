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

namespace {

// The level's indices of a model's primitives in one list, and the rendered range they cover.
struct WindingIndices {
    std::vector<std::uint32_t> indices;  // The level's indices, primitive by primitive.
    std::size_t first = 0;               // The first rendered index.
    std::size_t end = 0;                 // One past the last rendered index.
    bool valid = true;                   // False when a part stopped the gathering.
};

// Gathers the level's indices of each primitive of `input` into one list for the repair, with
// the rendered range of `output` (the same primitives as uploaded). `valid` is false when a part
// is not made of whole triangles, was resized, or runs past the level. `output` is not empty.
WindingIndices gather_winding_indices(
    const LevelData& level,
    const std::vector<Primitive>& input,
    const std::vector<Primitive>& output
) {
    WindingIndices result;

    result.first = output.front().first_index;
    result.end = result.first;

    // Gather the level's indices of each primitive into one list for the repair.
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto& source = input[i];
        const auto& destination = output[i];
        const auto source_end = std::size_t(source.first_index) + source.index_count;

        // A part not made of whole triangles, resized, or past the level stops the repair.
        if (source.index_count % 3 != 0 || source.index_count != destination.index_count
            || source_end > level.indices.size()) {
            result.valid = false;
            break;
        }

        result.indices.insert(
            result.indices.end(),
            level.indices.begin() + source.first_index,
            level.indices.begin() + static_cast<std::ptrdiff_t>(source_end)
        );
        result.first = std::min(result.first, std::size_t(destination.first_index));
        result.end =
            std::max(result.end, std::size_t(destination.first_index) + destination.index_count);
    }

    return result;
}

// Returns the repaired `gathered` indices placed back primitive by primitive at the rendered
// offsets of `output`, relative to the model's first vertex `base`, as the draw expects.
std::vector<std::uint32_t> placed_winding_indices(
    const std::vector<Primitive>& output, const WindingIndices& gathered, std::size_t base
) {
    // Preserve the rendered primitive offsets, including chunk-local vertex numbering.
    std::vector<std::uint32_t> repaired(gathered.end - gathered.first);
    std::size_t offset = 0;

    // Copy the repaired indices back primitive by primitive, at their rendered offsets.
    for (const auto& primitive : output) {
        auto at = repaired.begin() + (primitive.first_index - gathered.first);

        // Indices go back relative to the model's first vertex, as the draw expects.
        for (std::size_t i = 0; i < primitive.index_count; ++i) {
            at[i] = static_cast<std::uint32_t>(gathered.indices[offset++] - base);
        }
    }

    return repaired;
}

}  // namespace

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

            // Only a group that shows its back faces is repaired.
            if (!shows_back_faces(group, authored)) {
                continue;
            }

            repair.checked = true;
            repair_winding(level, group.model, repair);
        }
    }
}

bool LevelScene::shows_back_faces(const Group& group, bool authored) const {
    const auto& materials = m_classic_materials[group.model];

    // Only alpha blended (blend 1 and 3), cutout or authored glass shows its back faces.
    return group.blend == 1 || group.blend == 3 || materials.cutout
           || (authored && std::ranges::any_of(materials.slots, [&](int slot) {
                   return m_lighting->material_glass(material_model(group.model), slot);
               }));
}

void LevelScene::repair_winding(
    const LevelData& level, std::uint32_t model, RepairedWinding& repair
) {
    const auto& input = level.models[model].primitives;
    const auto& output = m_models[model].primitives;

    // The repair maps uploaded primitives one to one; a model that differs is left alone.
    if (input.empty() || input.size() != output.size()) {
        return;
    }

    auto gathered = gather_winding_indices(level, input, output);
    const auto base = buffers_of(model).first_vertex;

    // Skip indices below the model's first vertex, and meshes the repair could not fix.
    if (!gathered.valid
        || std::ranges::any_of(gathered.indices, [&](std::uint32_t i) { return i < base; })
        || !repair_mesh_winding(level.vertices, gathered.indices)) {
        return;
    }

    const auto repaired = placed_winding_indices(output, gathered, base);

    repair.first_index = static_cast<std::uint32_t>(gathered.first);
    repair.bytes = repaired.size() * sizeof(std::uint32_t);
    glGenBuffers(1, &repair.buffer);
    glBindBuffer(GL_ARRAY_BUFFER, repair.buffer);
    glBufferData(
        GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(repair.bytes), repaired.data(), GL_STATIC_DRAW
    );
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

}  // namespace openrac::scene
