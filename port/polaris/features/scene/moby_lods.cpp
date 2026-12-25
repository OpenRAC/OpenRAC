// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include <algorithm>
#include <cmath>

#include "common/json.h"
#include "common/log.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/lod_source.h"

namespace openrac::scene {

void load_moby_lods(LevelData& level) {
    if (level.dir.empty() || level.overridden_models || !level.mod_roots.empty()) {
        return;
    }

    json::Value data;
    std::string error;

    if (!json::parse_file((level.dir / "moby-lods.lod").string(), data, error)
        || data["version"].number() != 1) {
        return;
    }

    // Load each variant into scratch geometry so its materials and textures cannot change the
    // level's resolved material identities. Reuse the textures decoded by earlier variants.
    LevelData scratch;

    scratch.dir = level.dir;
    scratch.level = level.level;
    const std::size_t original_count = level.models.size();

    for (std::uint32_t index = 0; index < original_count; ++index) {
        const Model& high = level.models[index];
        const auto& record = data["models"][high.name];
        const double distance = record["distance"].number(-1);

        if (!(std::isfinite(distance) && distance > 0)) {
            continue;
        }

        const auto source = level.dir / "mobys" / high.name;

        if (!lod_source_matches(source, record["hash"].string())) {
            continue;
        }

        auto path = source;

        path.replace_extension(".lod");
        scratch.vertices.clear();
        scratch.indices.clear();
        scratch.models.clear();
        scratch.materials.clear();
        const auto loaded = load_model(path, scratch, error);

        if (!loaded) {
            continue;
        }

        const Model& low = scratch.models[*loaded];
        const auto& materials = record["materials"].items();

        if (low.primitives.empty() || materials.size() != low.primitives.size()
            || low.joints > high.joints) {
            continue;
        }

        Model variant = high;

        variant.material_source = index;
        variant.primitives.clear();
        bool valid = true;

        for (std::size_t n = 0; n < materials.size(); ++n) {
            const double slot = materials[n].number(-1);

            if (!(slot >= 0 && slot < static_cast<double>(high.primitives.size())
                  && std::floor(slot) == slot)) {
                valid = false;
                break;
            }

            const auto& high_primitive = high.primitives[static_cast<std::size_t>(slot)];
            auto primitive = low.primitives[n];

            primitive.material = high_primitive.material;
            primitive.appearance_material = high_primitive.appearance_material;
            primitive.first_index += static_cast<std::uint32_t>(level.indices.size());
            variant.primitives.push_back(primitive);
        }

        if (!valid) {
            continue;
        }

        for (int axis = 0; axis < 3; ++axis) {
            variant.min[axis] = std::min(high.min[axis], low.min[axis]);
            variant.max[axis] = std::max(high.max[axis], low.max[axis]);
        }

        const auto first = static_cast<std::uint32_t>(level.vertices.size());

        level.vertices
            .insert(level.vertices.end(), scratch.vertices.begin(), scratch.vertices.end());

        for (const auto vertex : scratch.indices) {
            level.indices.push_back(first + vertex);
        }

        level.moby_lods.emplace(
            index,
            ModelLod{static_cast<std::uint32_t>(level.models.size()), static_cast<float>(distance)}
        );
        level.models.push_back(std::move(variant));
    }

    log::info("moby LODs: {} authored alternate meshes", level.moby_lods.size());
}

}  // namespace openrac::scene
