// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Loading and selecting the retail scenery and moby LODs.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "common/json.h"
#include "common/log.h"
#include "common/stats.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/lod_source.h"
#include "polaris/features/world/gpu.h"
#include "polaris/gpu/device.h"

namespace openrac::scene {
using namespace render_detail;

namespace {
struct TieMorphStage {
    renderer::Vec3 delta{}, normal{};
    unsigned slots = 0;
};

struct TieMorphRecord {
    renderer::Vec3 centre{};
    std::array<float, 3> distances{};
    std::array<TieMorphStage, 2> stages{};
};

bool read_tie_morph(
    const json::Value& lod,
    const LevelData& level,
    const Model& model,
    const std::vector<json::Value>& descriptors,
    unsigned stage,
    std::map<unsigned, TieMorphRecord>& records
) {
    const auto& lists = lod["morph"].items();

    if (stage >= 2 || lists.size() != descriptors.size()) {
        return false;
    }

    for (unsigned p = 0; p < lists.size(); ++p) {
        const auto& primitive = model.primitives[p];
        const auto first = level.indices.begin() + primitive.first_index;
        const unsigned base = *std::min_element(first, first + primitive.index_count);
        const double count = descriptors[p]["vertices"].number();

        for (const auto& item : lists[p].items()) {
            const auto& fields = item.items();

            if (fields.size() != 9) {
                return false;
            }

            const double index = fields[0].number(-1), c1 = fields[4].number(-1),
                         c2 = fields[5].number(-1);

            if (!(index >= 0 && index < count && std::floor(index) == index && c1 >= 0 && c1 < 64
                  && std::floor(c1) == c1 && c2 >= 0 && c2 < 64 && std::floor(c2) == c2)) {
                return false;
            }

            TieMorphStage value;

            for (unsigned axis = 0; axis < 3; ++axis) {
                value.delta[axis] = static_cast<float>(fields[1 + axis].number());
                value.normal[axis] = static_cast<float>(fields[6 + axis].number());

                if (!std::isfinite(value.delta[axis]) || !std::isfinite(value.normal[axis])) {
                    return false;
                }
            }

            value.slots = 0x1000u | static_cast<unsigned>(c1) | (static_cast<unsigned>(c2) << 6);
            records[base + static_cast<unsigned>(index)].stages[stage] = value;
        }
    }

    return true;
}
}  // namespace

void LevelScene::prepare_tie_lods(const LevelData& level, std::vector<std::uint32_t>& indices) {
    m_tie_lods.clear();
    m_tie_lod_morph.clear();
    m_tie_morph_padding.clear();
    m_tie_morph_first = m_tie_morph_count = 0;

    if (level.dir.empty() || level.overridden_models || !level.mod_roots.empty()) {
        return;
    }

    const auto path = level.dir / "tie-lods.lod";
    std::error_code file_error;

    if (!std::filesystem::is_regular_file(path, file_error)) {
        return;
    }

    json::Value data;
    std::string error;

    if (!json::parse_file(path.string(), data, error) || data["version"].number() != 1) {
        return;
    }

    m_tie_lods.resize(level.models.size());
    m_tie_lod_morph.resize(level.models.size());
    m_tie_morph_padding.resize(level.models.size());
    std::map<unsigned, TieMorphRecord> morph_records;
    const bool can_morph = renderer::enhanced_rendering_available();
    std::size_t added = 0;

    for (std::size_t m = 0; m < level.models.size(); ++m) {
        const auto& original = level.models[m];
        const auto& record = data["models"][original.name];
        const auto& descriptors = record["primitives"].items();

        if (descriptors.empty() || descriptors.size() != original.primitives.size()) {
            continue;
        }

        // The indices refer to the exported mesh's original vertex order.
        if (!lod_source_matches(level.dir / "ties" / original.name, record["hash"].string())) {
            continue;
        }

        std::map<unsigned, TieMorphRecord> model_morph;
        std::array<float, 3> distances{};
        bool morphable = false;

        for (const auto& lod : record["lods"].items()) {
            const float distance = static_cast<float>(lod["distance"].number(-1));
            const auto& lists = lod["indices"].items();

            if (!(std::isfinite(distance) && distance > 0) || lists.size() != descriptors.size()) {
                continue;
            }

            Model model = original;

            model.material_source = static_cast<std::uint32_t>(m);
            std::vector<std::uint32_t> replacement;
            bool valid = true;

            for (std::size_t p = 0; p < lists.size() && valid; ++p) {
                auto& primitive = model.primitives[p];
                const auto& list = lists[p].items();
                const std::size_t end = std::size_t(primitive.first_index) + primitive.index_count;
                const double count = descriptors[p]["vertices"].number(-1);

                if (end > level.indices.size() || !primitive.index_count || list.size() % 3 != 0
                    || descriptors[p]["source_count"].number(-1) != primitive.index_count
                    || !(count > 0 && count <= static_cast<double>(level.vertices.size()))) {
                    valid = false;
                    break;
                }

                const auto first = level.indices.begin() + primitive.first_index;

                const auto [low, high] = std::minmax_element(first, level.indices.begin() + end);

                if (*high >= level.vertices.size() || double(*high - *low + 1) != count) {
                    valid = false;
                    break;
                }

                primitive.first_index =
                    static_cast<std::uint32_t>(indices.size() + replacement.size());
                primitive.index_count = static_cast<std::uint32_t>(list.size());

                for (const auto& index : list) {
                    const double n = index.number(-1);

                    if (!(n >= 0 && n < count && std::floor(n) == n)) {
                        valid = false;
                        break;
                    }

                    replacement.push_back(*low + static_cast<std::uint32_t>(n));
                }
            }

            if (!valid || replacement.empty()) {
                continue;
            }

            const unsigned stage = static_cast<unsigned>(m_tie_lods[m].size());
            const bool has_morph = can_morph && lod["morph"].is_array();

            if (has_morph) {
                const float start = static_cast<float>(lod["morph_start"].number(-1));

                if (stage >= 2 || !(std::isfinite(start) && start >= 0 && start < distance)
                    || (stage && distances[stage] != start)
                    || !read_tie_morph(lod, level, original, descriptors, stage, model_morph)) {
                    break;
                }

                distances[stage] = start;
                distances[stage + 1] = distance;
                morphable = true;
            }

            m_tie_lods[m].push_back({distance, static_cast<std::uint32_t>(m_models.size())});
            indices.insert(indices.end(), replacement.begin(), replacement.end());
            m_models.push_back(std::move(model));
            ++added;
        }

        if (morphable) {
            m_tie_lod_morph[m] = true;

            for (auto& [vertex, value] : model_morph) {
                value.centre =
                    {(original.min[0] + original.max[0]) * .5f,
                     (original.min[1] + original.max[1]) * .5f,
                     (original.min[2] + original.max[2]) * .5f};
                value.distances = distances;

                for (const auto& stage : value.stages) {
                    for (unsigned axis = 0; axis < 3; ++axis) {
                        m_tie_morph_padding[m][axis] =
                            std::max(m_tie_morph_padding[m][axis], std::abs(stage.delta[axis]));
                    }
                }

                morph_records.emplace(vertex, value);
            }

            for (unsigned axis = 0; axis < 3; ++axis) {
                const float pad = m_tie_morph_padding[m][axis];

                m_models[m].min[axis] -= pad;
                m_models[m].max[axis] += pad;

                for (const auto& lod : m_tie_lods[m]) {
                    m_models[lod.model].min[axis] -= pad;
                    m_models[lod.model].max[axis] += pad;
                }
            }
        }
    }

    if (added == 0) {
        m_tie_lods.clear();
    }

    if (!morph_records.empty()) {
        const unsigned first = morph_records.begin()->first;
        const unsigned count = morph_records.rbegin()->first - first + 1;
        const unsigned map_texels = (count + 3) / 4;

        if (map_texels + morph_records.size() * 5 <= renderer::gpu::limits().buffer_texels) {
            std::vector<std::uint32_t> words(map_texels * 4, 0);
            unsigned ref = 1;

            const auto append = [&](const renderer::Vec3& values, unsigned last) {
                for (float value : values) {
                    words.push_back(std::bit_cast<unsigned>(value));
                }

                words.push_back(last);
            };

            for (const auto& [vertex, value] : morph_records) {
                words[vertex - first] = ref++;
                append(value.centre, std::bit_cast<unsigned>(value.distances[0]));

                for (unsigned stage = 0; stage < 2; ++stage) {
                    append(
                        value.stages[stage].delta,
                        std::bit_cast<unsigned>(value.distances[stage + 1])
                    );
                    append(value.stages[stage].normal, value.stages[stage].slots);
                }
            }

            renderer::world::upload_records(m_tie_morph_records, words, false);
            m_tie_morph_first = first;
            m_tie_morph_count = count;
            log::info("tie morphing: {} authored migrating vertices", morph_records.size());
        } else {
            for (unsigned m = 0; m < m_tie_lod_morph.size(); ++m) {
                if (m_tie_lod_morph[m]) {
                    m_tie_lods[m].clear();
                }
            }
        }
    }

    log::info("tie LODs: {} authored index meshes", added);
}

bool LevelScene::tie_morphing_model(std::uint32_t model) const {
    if (!m_tie_morph_count || model >= m_models.size()) {
        return false;
    }

    const auto source = m_models[model].material_source.value_or(model);

    return source < m_tie_lod_morph.size() && m_tie_lod_morph[source] && !m_tie_lods[source].empty()
           && model != m_tie_lods[source].back().model;
}

void LevelScene::prepare_shrub_lod_shapes(const LevelData& level) {
    const auto& shrubs = level.instances[static_cast<std::size_t>(Layer::Shrubs)];

    m_shrub_lod_shapes.clear();
    json::Value lods;
    std::string error;

    if (!m_shrub_billboards.empty() && !level.overridden_models && level.mod_roots.empty()
        && json::parse_file((level.dir / "shrub-lods.lod").string(), lods, error)
        && lods["version"].number() == 1) {
        std::map<std::uint32_t, std::array<float, 4>> shapes;

        m_shrub_lod_shapes.resize(shrubs.size());

        for (std::size_t i = 0; i < shrubs.size(); ++i) {
            const auto model = shrubs[i].model;

            if (m_shrub_billboards[i] < 0 || model >= level.models.size()) {
                continue;
            }

            auto [found, inserted] = shapes.try_emplace(model);

            if (inserted) {
                const auto& name = level.models[model].name;
                const auto& record = lods["models"][name];
                const auto& dims = record["dimensions"].items();

                if (dims.size() == 3
                    && lod_source_matches(level.dir / "shrubs" / name, record["hash"].string())) {
                    auto& shape = found->second;

                    for (int axis = 0; axis < 3; ++axis) {
                        shape[axis] = static_cast<float>(dims[axis].number());
                    }

                    shape[3] = static_cast<float>(record["fade"].number(-1));

                    if (!(shape[0] > 0 && shape[1] > 0 && shape[3] >= 0
                          && std::ranges::all_of(shape, [](float v) {
                                 return std::isfinite(v);
                             }))) {
                        shape = {};
                    }
                }
            }

            m_shrub_lod_shapes[i] = found->second;
        }

        if (std::ranges::none_of(m_shrub_lod_shapes, [](const auto& shape) {
                return shape[0] > 0;
            })) {
            m_shrub_lod_shapes.clear();
        }
    }
}

bool LevelScene::choose_tie_lods(Scenery& scenery, const renderer::Vec3& eye, float scale) const {
    if (m_tie_lods.empty()) {
        return false;
    }

    const bool first = scenery.render_models.size() != scenery.source.size();

    scenery.render_models.resize(scenery.source.size());
    bool changed = false;

    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        const auto& instance = scenery.source[i];
        const auto old = first ? instance.model : scenery.render_models[i];
        auto model = instance.model;

        if (scenery.drawn[i] && model < m_tie_lods.size()) {
            const auto& matrix = instance.matrix;
            const auto& centre = scenery.centres[i];

            if (model < m_tie_lod_morph.size() && m_tie_lod_morph[model]) {
                const float depth =
                    (centre[0] * m_terrain_morph_depth[0] + centre[1] * m_terrain_morph_depth[1]
                     + centre[2] * m_terrain_morph_depth[2] + m_terrain_morph_depth[3])
                    * m_tie_morph_scale;

                for (const auto& lod : m_tie_lods[instance.model]) {
                    if (depth >= lod.distance) {
                        model = lod.model;
                    }
                }

                changed |= model != old;
                scenery.render_models[i] = model;
                continue;
            }

            const renderer::Vec3 delta{centre[0] - eye[0], centre[1] - eye[1], centre[2] - eye[2]};
            const float squared_distance = renderer::dot(delta, delta);
            float squared_scale = 0.f;

            for (int axis = 0; axis < 3; ++axis) {
                const renderer::Vec3 column{
                    matrix[4 * axis], matrix[4 * axis + 1], matrix[4 * axis + 2]
                };
                squared_scale = std::max(squared_scale, renderer::dot(column, column));
            }

            // Retain the full mesh considerably beyond the game's original transition distances.
            bool reached_old_lod = old == model;

            for (const auto& lod : m_tie_lods[instance.model]) {
                reached_old_lod |= old == lod.model;
                const float margin = reached_old_lod && old != lod.model ? 1.1f : .9f;

                const float extended =
                    scale > 1.f || scale <= 0.f ? std::max(8.f, scale * 2.f) : 1.f;
                const float distance = lod.distance * extended * margin;

                if (squared_distance >= distance * distance * squared_scale) {
                    model = lod.model;
                }
            }
        }

        changed |= model != old;
        scenery.render_models[i] = model;
    }

    return changed;
}

void LevelScene::choose_moby_lods(
    std::vector<Instance>& instances,
    std::span<const Instance> captured,
    const LevelData& level,
    const renderer::Vec3& eye,
    float scale
) {
    if (level.moby_lods.empty()) {
        return;
    }

    std::unordered_map<std::uint64_t, std::uint32_t> next;

    next.reserve(m_moby_lod_history.size());
    const float extended = scale <= 0.f ? 4.f : std::max(1.f, scale);
    std::size_t selected = 0;

    // A moby's model holds from frame to frame, so its last choice widens the range it stays in.
    for (std::size_t i = 0; i < instances.size(); ++i) {
        auto& instance = instances[i];
        const auto lod = level.moby_lods.find(instance.model);

        if (lod == level.moby_lods.end() || instance.hero_shadow_caster
            || instance.moby_light[3] > 1.5f) {
            continue;
        }

        const auto previous = m_moby_lod_history.find(instance.temporal_id);

        const bool was_low =
            previous != m_moby_lod_history.end() && previous->second == lod->second.model;
        // The sphere of the last tick, the same for every frame drawn until the next one.
        const auto& sphere = i < captured.size() ? captured[i].world_sphere : instance.world_sphere;
        const float radius = std::max(0.f, sphere[3]);
        const auto* centre = radius > 0.f ? sphere.data() : instance.matrix.data() + 12;
        const renderer::Vec3 delta{centre[0] - eye[0], centre[1] - eye[1], centre[2] - eye[2]};
        const float distance = lod->second.distance * extended * (was_low ? .9f : 1.1f) + radius;

        if (renderer::dot(delta, delta) > distance * distance) {
            instance.model = lod->second.model;

            if (instance.temporal_id) {
                next.emplace(instance.temporal_id, instance.model);
            }

            ++selected;
        }
    }

    m_moby_lod_history.swap(next);
    stats::gauge("moby lod instances", static_cast<double>(selected));
}

void LevelScene::choose_shrub_lods(const renderer::Camera& camera, float scale, int height) {
    if (shrub_draws_usable() || m_shrub_lod_shapes.empty() || height <= 0) {
        return;
    }

    const auto& scenery = m_scenery[1];
    const auto& moved = m_moved[1];

    m_shrub_draws.assign(scenery.source.size(), {});
    const float tx = camera.projection[0] != 0.0f ? 1.0f / camera.projection[0] : 0.0f;
    const float ty = camera.projection[5] != 0.0f ? 1.0f / camera.projection[5] : 0.0f;
    const float reach = std::sqrt(1.0f + tx * tx + ty * ty);
    const float extension = scale > 0 ? std::max(1.f, scale) : 4.f;
    const float focal = std::abs(camera.projection[5]) * static_cast<float>(height) * .5f;
    const auto sides = frustum_sides(renderer::multiply(camera.projection, camera.view));
    unsigned billboards = 0;

    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        if (i < moved.state.size() && moved.state[i] != 0) {
            continue;
        }

        const auto& centre = scenery.centres[i];

        const renderer::Vec3 delta{
            centre[0] - camera.position[0],
            centre[1] - camera.position[1],
            centre[2] - camera.position[2]
        };
        const float squared = renderer::dot(delta, delta);

        if (scale > 0 && !scenery.distances.empty()) {
            const bool retained = i < scenery.drawn.size() && scenery.drawn[i];
            const float limit = scenery.distances[i] * scale * reach;
            const float distance = limit + (retained ? 8.f : 0.f);

            if (limit <= 0 || squared > distance * distance) {
                continue;
            }
        }

        auto& draw = m_shrub_draws[i];

        draw.mesh = 0x80;
        const auto& shape = m_shrub_lod_shapes[i];

        if (shape[0] <= 0 || m_shrub_billboards[i] < 0) {
            continue;
        }

        const float depth = -renderer::transform_point(camera.view, centre)[2];

        if (depth <= 0.0f) {
            continue;
        }

        const auto& matrix = scenery.source[i].matrix;

        const auto column_length = [&](int axis) {
            const renderer::Vec3 column{
                matrix[axis * 4], matrix[axis * 4 + 1], matrix[axis * 4 + 2]
            };
            return std::sqrt(renderer::dot(column, column));
        };
        const float width = shape[0] * std::max(column_length(0), column_length(1));
        const float size = shape[1] * column_length(2);
        // Only switch small projected meshes, even when the original distance is much nearer.
        const float pixels = std::max(width, size) * focal / depth;

        const float fraction = std::min(
            std::clamp((depth - shape[3] * extension) / (8.f * extension), 0.f, 1.f),
            std::clamp((32.f - pixels) / 12.f, 0.f, 1.f)
        );

        if (fraction <= 0.0f) {
            continue;
        }

        draw.billboard = static_cast<std::uint8_t>(std::round(fraction * 128.f));
        draw.mesh = static_cast<std::uint8_t>(128 - draw.billboard);
        const renderer::Vec3 from_eye{
            matrix[12] - camera.position[0],
            matrix[13] - camera.position[1],
            matrix[14] - camera.position[2]
        };
        const float length = std::sqrt(renderer::dot(from_eye, from_eye));

        if (length <= 0.0f) {
            draw.billboard = 0;
            draw.mesh = 0x80;
            continue;
        }

        const float x = from_eye[0] / length, y = from_eye[1] / length;

        draw.billboard_matrix =
            {x,
             y,
             0,
             0,
             width * y,
             -width * x,
             0,
             0,
             0,
             0,
             size,
             0,
             matrix[12],
             matrix[13],
             matrix[14] + shape[2] * column_length(2),
             1};

        // Fully faded shrubs have no mesh or shadow pass. Avoid creating their effect instances
        // when even the entire billboard (with room for projection jitter) is outside the view.
        if (draw.mesh == 0) {
            const auto& placement = draw.billboard_matrix;
            const float margin = depth * .005f + .1f;
            const float dx = std::abs(placement[4]) * .5f + margin;
            const float dy = std::abs(placement[5]) * .5f + margin;

            const renderer::Vec3 low{
                placement[12] - dx, placement[13] - dy, placement[14] - margin
            };
            const renderer::Vec3 high{
                placement[12] + dx, placement[13] + dy, placement[14] + size + margin
            };

            if (outside(sides, low, high)) {
                draw.billboard = 0;
            }
        }

        billboards += draw.billboard != 0;
    }

    stats::gauge("shrub LOD billboards", static_cast<double>(billboards));
}

}  // namespace openrac::scene
