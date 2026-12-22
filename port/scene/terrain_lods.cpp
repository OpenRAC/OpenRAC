// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>

#include "common/json.h"
#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "scene/level_renderer.h"
#include "scene/lod_source.h"

namespace openrac::scene {
namespace {
struct MorphNode {
    renderer::Vec3 position{};
    renderer::Vec3 normal{};
    std::array<float, 2> uv{};
    std::array<float, 4> colour{};
    unsigned tier = 0;
    unsigned parent[2]{};
    float distance = 0;
};

struct AuthoredNode {
    renderer::Vec3 position{}, low{}, high{};
    unsigned tier = 0;
    unsigned parent[2]{};
};

struct PrimitiveMorph {
    unsigned first = 0, base = 0, count = 0;
    const Primitive* primitive = nullptr;
};

using ReplacementLods = std::array<std::vector<std::uint32_t>, 3>;

// Resolve an authored position in this material's vertex stream. Texture seams can duplicate
// positions; prefer the UV closest to the child so the collapse stays on its texture chart.
unsigned parent_vertex(
    const std::vector<MorphNode>& nodes,
    const PrimitiveMorph& primitive,
    const renderer::Vec3& position,
    const MorphNode& child
) {
    unsigned best = std::numeric_limits<unsigned>::max();
    float distance = std::numeric_limits<float>::infinity();
    for (unsigned i = primitive.base; i < primitive.base + primitive.count; ++i) {
        const auto& candidate = nodes[i];
        if (candidate.position != position) {
            continue;
        }
        const float x = candidate.uv[0] - child.uv[0], y = candidate.uv[1] - child.uv[1];
        const float d = x * x + y * y;
        if (d < distance) {
            best = i;
            distance = d;
        }
    }
    return best;
}

unsigned collapsed_vertex(const std::vector<MorphNode>& nodes, unsigned index, unsigned lod) {
    while (nodes[index].tier >= 3 - lod) {
        index = nodes[index].parent[0];
    }
    return index;
}

// The PS2 replaces the migrating vertex info by its first parent's info. Build each coarse list
// from the very same fine triangles after that collapse, dropping the resulting degenerates.
// Independent triangulation of a nonplanar coarse face can otherwise change its shape abruptly.
ReplacementLods collapse_primitive(
    const LevelData& level,
    const PrimitiveMorph& primitive,
    const std::vector<MorphNode>& nodes,
    const std::array<bool, 3>& available
) {
    ReplacementLods result;
    const auto& source = *primitive.primitive;
    for (unsigned lod = 1; lod <= 2; ++lod) {
        if (!available[lod]) {
            continue;
        }
        auto& indices = result[lod];
        for (unsigned i = 0; i < source.index_count; i += 3) {
            std::array<unsigned, 3> triangle{};
            for (unsigned j = 0; j < 3; ++j) {
                const unsigned local = level.indices[source.first_index + i + j] - primitive.first;
                triangle[j] = collapsed_vertex(nodes, primitive.base + local, lod);
            }
            if (triangle[0] != triangle[1] && triangle[1] != triangle[2]
                && triangle[2] != triangle[0]) {
                for (unsigned vertex : triangle) {
                    indices.push_back(primitive.first + vertex - primitive.base);
                }
            }
        }
    }
    return result;
}

// Extend the position-based authored links to each primitive's actual vertex attributes. If a
// material seam cannot express both parents, keep that position fixed in every primitive.
bool append_morph(
    const json::Value& record,
    const LevelData& level,
    const Model& terrain,
    float distance,
    std::array<bool, 3>& available,
    std::vector<MorphNode>& nodes,
    std::vector<std::pair<unsigned, unsigned>>& mapping,
    renderer::Vec3& padding,
    std::vector<ReplacementLods>& replacement
) {
    const auto& source = record["morph_nodes"].items();
    std::vector<AuthoredNode> authored;
    for (const auto& value : source) {
        const auto& fields = value.items();
        if (fields.size() != 6) {
            return false;
        }
        AuthoredNode node;
        for (int axis = 0; axis < 3; ++axis) {
            node.position[axis] =
                static_cast<float>(fields[axis].number(std::numeric_limits<double>::quiet_NaN()));
            if (!std::isfinite(node.position[axis])) {
                return false;
            }
        }
        node.low = node.high = node.position;
        const double tier = fields[3].number(-1);
        if (!(tier >= 0 && tier <= 2 && std::floor(tier) == tier)) {
            return false;
        }
        node.tier = static_cast<unsigned>(tier);
        if (node.tier) {
            for (unsigned parent = 0; parent < 2; ++parent) {
                const double n = fields[4 + parent].number(-1);
                if (!(n >= 0 && n < static_cast<double>(authored.size()) && std::floor(n) == n)) {
                    return false;
                }
                node.parent[parent] = static_cast<unsigned>(n);
                const auto& p = authored[node.parent[parent]];
                if (p.tier >= node.tier) {
                    return false;
                }
                for (int axis = 0; axis < 3; ++axis) {
                    node.low[axis] = std::min(node.low[axis], p.low[axis]);
                    node.high[axis] = std::max(node.high[axis], p.high[axis]);
                }
            }
        }
        authored.push_back(node);
    }

    constexpr unsigned missing = std::numeric_limits<unsigned>::max();
    std::vector<MorphNode> local;
    std::vector<unsigned> authored_refs;
    std::vector<PrimitiveMorph> primitives;
    std::vector<bool> fixed(authored.size(), false);
    for (const auto& descriptor : record["primitives"].items()) {
        const auto& primitive =
            terrain.primitives[static_cast<unsigned>(descriptor["primitive"].number())];
        const auto begin = level.indices.begin() + primitive.first_index;
        const unsigned first = *std::min_element(begin, begin + primitive.index_count);
        const unsigned count = static_cast<unsigned>(descriptor["vertices"].number());
        const PrimitiveMorph stream{first, static_cast<unsigned>(local.size()), count, &primitive};
        primitives.push_back(stream);
        for (unsigned i = 0; i < count; ++i) {
            const auto& vertex = level.vertices[first + i];
            MorphNode node;
            std::copy_n(vertex.position, 3, node.position.begin());
            std::copy_n(vertex.normal, 3, node.normal.begin());
            std::copy_n(vertex.uv, 2, node.uv.begin());
            std::copy_n(vertex.colour, 4, node.colour.begin());
            node.distance = distance;
            local.push_back(node);
            authored_refs.push_back(missing);
        }
        for (const auto& item : descriptor["morph"].items()) {
            const auto& pair = item.items();
            if (pair.size() != 2) {
                return false;
            }
            const double vertex = pair[0].number(-1), ref = pair[1].number(-1);
            if (!(vertex >= 0 && vertex < count && std::floor(vertex) == vertex && ref >= 0
                  && ref < static_cast<double>(authored.size()) && std::floor(ref) == ref)) {
                return false;
            }
            const unsigned index = stream.base + static_cast<unsigned>(vertex);
            const unsigned node_index = static_cast<unsigned>(ref);
            auto& node = local[index];
            const auto& parentage = authored[node_index];
            if (authored_refs[index] != missing || !parentage.tier
                || node.position != parentage.position) {
                return false;
            }
            authored_refs[index] = node_index;
            node.tier = parentage.tier;
            for (unsigned j = 0; j < 2; ++j) {
                node.parent[j] =
                    parent_vertex(local, stream, authored[parentage.parent[j]].position, node);
                if (node.parent[j] == missing) {
                    fixed[node_index] = true;
                }
            }
        }
    }
    for (unsigned i = 0; i < local.size(); ++i) {
        if (authored_refs[i] != missing && fixed[authored_refs[i]]) {
            local[i].tier = 0;
        }
    }
    // A texture seam can have no authored lower tier in this primitive. Its chosen endpoint still
    // has to be a genuine earlier-tier vertex, and the entire shared position stays fixed otherwise.
    for (unsigned i = 0; i < local.size(); ++i) {
        const auto& node = local[i];
        if (node.tier
            && (local[node.parent[0]].tier >= node.tier
                || local[node.parent[1]].tier >= node.tier)) {
            fixed[authored_refs[i]] = true;
        }
    }
    for (unsigned i = 0; i < local.size(); ++i) {
        if (authored_refs[i] != missing && fixed[authored_refs[i]]) {
            local[i].tier = 0;
        }
    }
    std::array<std::size_t, 3> totals{};
    for (const auto& primitive : primitives) {
        replacement.push_back(collapse_primitive(level, primitive, local, available));
        totals[0] += primitive.primitive->index_count;
        for (unsigned lod = 1; lod <= 2; ++lod) {
            totals[lod] += replacement.back()[lod].size();
        }
    }
    for (unsigned lod = 1; lod <= 2; ++lod) {
        available[lod] = available[lod] && totals[lod] > 0 && totals[lod] < totals[0];
    }
    if (!available[1] && !available[2]) {
        return false;
    }
    if (!available[2]) {
        for (auto& node : local) {
            if (node.tier == 1) {
                node.tier = 0;
            }
        }
    }
    const unsigned base = static_cast<unsigned>(nodes.size());
    for (const auto& primitive : primitives) {
        for (unsigned i = 0; i < primitive.count; ++i) {
            const unsigned at = primitive.base + i;
            const auto& node = local[at];
            if (!node.tier) {
                continue;
            }
            const auto& bounds = authored[authored_refs[at]];
            for (int axis = 0; axis < 3; ++axis) {
                padding[axis] = std::max(
                    {padding[axis],
                     node.position[axis] - bounds.low[axis],
                     bounds.high[axis] - node.position[axis]}
                );
            }
            mapping.emplace_back(primitive.first + i, base + at);
        }
    }
    for (auto& node : local) {
        if (node.tier) {
            node.parent[0] += base;
            node.parent[1] += base;
        }
        nodes.push_back(node);
    }
    return true;
}
}  // namespace

void LevelScene::prepare_terrain_lods(const LevelData& level, std::vector<std::uint32_t>& indices) {
    m_terrain_lods.clear();
    m_terrain_lod_active = false;
    m_terrain_morph_first = m_terrain_morph_count = 0;
    m_terrain_morph_padding = {};
    const bool can_morph = gl::is_vulkan() && gl::enhanced_rendering_available();
    if (can_morph) {
        // All enhanced scene programs have the sampler, even when this level has no morphs.
        m_terrain_morph_records.upload({}, renderer::world::RecordBuffer::Format::Rgba32ui, false);
    }
    if (level.dir.empty() || level.overridden_models || !level.mod_roots.empty()) {
        return;
    }
    json::Value data;
    std::string error;
    if (!json::parse_file((level.dir / "terrain-lods.lod").string(), data, error)
        || data["version"].number() != 1
        || !lod_source_matches(level.dir / "terrain.glb", data["hash"].string())) {
        return;
    }
    const auto terrain = std::ranges::find_if(level.models, [](const Model& model) {
        return model.name == "terrain.glb";
    });
    if (terrain == level.models.end()) {
        return;
    }
    const auto model = static_cast<std::uint32_t>(terrain - level.models.begin());
    const auto sorted = m_opaque[model];
    // The material-sorted copy preserves the original order within each material.
    std::vector<std::uint32_t> order(terrain->primitives.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        return terrain->primitives[a].material < terrain->primitives[b].material;
    });
    std::vector<std::uint32_t> sorted_slot(order.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) {
        sorted_slot[order[i]] = i;
    }

    std::vector<MorphNode> morph_nodes;
    std::vector<std::pair<unsigned, unsigned>> morph_mapping;
    unsigned unsafe_transitions = 0;
    for (const auto& record : data["fragments"].items()) {
        TerrainLodFragment fragment;
        const auto& centre = record["centre"].items();
        if (centre.size() != 3) {
            continue;
        }
        for (int axis = 0; axis < 3; ++axis) {
            fragment.centre[axis] = static_cast<float>(centre[axis].number());
        }
        fragment.radius = static_cast<float>(record["radius"].number(-1));
        fragment.distance = static_cast<float>(record["distance"].number(-1));
        if (!(std::isfinite(fragment.radius) && fragment.radius >= 0
              && std::isfinite(fragment.distance) && fragment.distance > 0
              && std::ranges::all_of(fragment.centre, [](float v) { return std::isfinite(v); }))) {
            continue;
        }
        const auto& primitives = record["primitives"].items();
        if (primitives.empty()) {
            continue;
        }
        fragment.available[1] = primitives.front()["lod1"].is_array();
        fragment.available[2] = primitives.front()["lod2"].is_array();
        std::vector<std::uint32_t> replacement;
        bool valid = true;
        for (const auto& descriptor : primitives) {
            const double p = descriptor["primitive"].number(-1);
            if (!(p >= 0 && p < static_cast<double>(terrain->primitives.size())
                  && std::floor(p) == p)) {
                valid = false;
                break;
            }
            const auto slot = static_cast<std::uint32_t>(p);
            const auto& original = terrain->primitives[slot];
            const auto end = std::size_t(original.first_index) + original.index_count;
            const double count = descriptor["vertices"].number(-1);
            // Blended terrain keeps its original ordered geometry across all passes.
            if (original.terrain_fragment < 0 || !original.index_count || original.index_count % 3
                || end > level.indices.size() || m_materials[original.material].blend
                || !(count > 0 && count <= static_cast<double>(level.vertices.size()))
                || descriptor["source_count"].number(-1) != original.index_count) {
                valid = false;
                break;
            }
            const auto [low, high] = std::minmax_element(
                level.indices.begin() + original.first_index, level.indices.begin() + end
            );
            if (*high >= level.vertices.size() || double(*high - *low + 1) != count) {
                valid = false;
                break;
            }
            TerrainLodBinding binding;
            binding.model = model;
            binding.primitive = slot;
            binding.ranges[0] = {original.first_index, original.index_count};
            for (unsigned lod = 1; lod <= 2; ++lod) {
                if (!fragment.available[lod]) {
                    continue;
                }
                const auto& list = descriptor[lod == 1 ? "lod1" : "lod2"];
                if (!list.is_array() || list.items().size() % 3 != 0) {
                    valid = false;
                    break;
                }
                const auto first = static_cast<std::uint32_t>(indices.size() + replacement.size());
                for (const auto& index : list.items()) {
                    const double n = index.number(-1);
                    if (!(n >= 0 && n < count && std::floor(n) == n)) {
                        valid = false;
                        break;
                    }
                    replacement.push_back(*low + static_cast<std::uint32_t>(n));
                }
                binding.ranges[lod] = {first, static_cast<std::uint32_t>(list.items().size())};
            }
            if (!valid) {
                break;
            }
            fragment.bindings.push_back(binding);
            if (sorted != model) {
                binding.model = sorted;
                binding.primitive = sorted_slot[slot];
                const auto& copy = m_models[sorted].primitives[binding.primitive];
                binding.ranges[0] = {copy.first_index, copy.index_count};
                fragment.bindings.push_back(binding);
            }
        }
        if (valid && !replacement.empty()) {
            const auto original_availability = fragment.available;
            std::vector<ReplacementLods> collapsed;
            fragment.morph = can_morph
                             && append_morph(
                                 record,
                                 level,
                                 *terrain,
                                 fragment.distance,
                                 fragment.available,
                                 morph_nodes,
                                 morph_mapping,
                                 m_terrain_morph_padding,
                                 collapsed
                             );
            if (can_morph) {
                for (unsigned lod = 1; lod <= 2; ++lod) {
                    unsafe_transitions +=
                        original_availability[lod] && (!fragment.morph || !fragment.available[lod]);
                }
            }
            if (can_morph && !fragment.morph) {
                continue;
            }
            if (fragment.morph) {
                replacement.clear();
                const unsigned copies = sorted == model ? 1 : 2;
                for (std::size_t p = 0; p < collapsed.size(); ++p) {
                    for (unsigned lod = 1; lod <= 2; ++lod) {
                        if (!fragment.available[lod]) {
                            continue;
                        }
                        const auto& list = collapsed[p][lod];
                        const auto first =
                            static_cast<std::uint32_t>(indices.size() + replacement.size());
                        for (unsigned copy = 0; copy < copies; ++copy) {
                            fragment.bindings[p * copies + copy]
                                .ranges[lod] = {first, static_cast<std::uint32_t>(list.size())};
                        }
                        replacement.insert(replacement.end(), list.begin(), list.end());
                    }
                }
            }
            indices.insert(indices.end(), replacement.begin(), replacement.end());
            m_terrain_lods.push_back(std::move(fragment));
        }
    }
    if (!morph_mapping.empty()) {
        std::ranges::sort(morph_mapping);
        const unsigned first = morph_mapping.front().first;
        const unsigned count = morph_mapping.back().first - first + 1;
        const unsigned map_texels = (count + 3) / 4;
        gl::GLint limit = 0;
        gl::glGetIntegerv(gl::GL_MAX_TEXTURE_BUFFER_SIZE, &limit);
        if (map_texels + morph_nodes.size() * 4 <= static_cast<std::size_t>(std::max(0, limit))) {
            std::vector<std::uint32_t> words(map_texels * 4, 0);
            for (const auto& [vertex, ref] : morph_mapping) {
                words[vertex - first] = ref + 1;
            }
            for (const auto& node : morph_nodes) {
                for (float value : node.position) {
                    words.push_back(std::bit_cast<std::uint32_t>(value));
                }
                words.push_back(node.tier);
                words.push_back(node.parent[0]);
                words.push_back(node.parent[1]);
                words.push_back(std::bit_cast<std::uint32_t>(0.5f / node.distance));
                words.push_back(std::bit_cast<std::uint32_t>(node.uv[1]));
                for (float value : node.normal) {
                    words.push_back(std::bit_cast<std::uint32_t>(value));
                }
                words.push_back(std::bit_cast<std::uint32_t>(node.uv[0]));
                for (float value : node.colour) {
                    words.push_back(std::bit_cast<std::uint32_t>(value));
                }
            }
            m_terrain_morph_records
                .upload(words, renderer::world::RecordBuffer::Format::Rgba32ui, false);
            m_terrain_morph_first = first;
            m_terrain_morph_count = count;
            log::info(
                "terrain morphing: {} vertices, {} authored refinement nodes",
                morph_mapping.size(),
                morph_nodes.size()
            );
        } else {
            m_terrain_lods.clear();
            m_terrain_morph_padding = {};
            log::warn("terrain morphing exceeds the texture buffer limit; retaining full detail");
        }
    }
    if (unsafe_transitions) {
        log::info(
            "terrain morphing: retained detail at {} unsafe LOD transitions", unsafe_transitions
        );
    }
    log::info("terrain LODs: {} seam-preserving fragments", m_terrain_lods.size());
}

void LevelScene::choose_terrain_lods(
    const renderer::Vec3& eye, float scale, float reach, const renderer::Mat4& view
) {
    // Drawing farther should not keep all terrain at its highest detail. Preserve a generous
    // distance margin over the original game's morph thresholds at extended draw distances.
    const float extended = scale <= 0.f ? 2.f : std::clamp(scale, 1.f, 2.f);
    m_terrain_morph_scale = 1.f / extended;
    m_tie_morph_scale = scale > 1.f || scale <= 0.f ? 1.f / std::max(8.f, scale * 2.f) : 1.f;
    m_terrain_morph_depth = {-view[2], -view[6], -view[10], -view[14]};
    bool changed = false;
    std::array<unsigned, 3> counts{};
    for (auto& fragment : m_terrain_lods) {
        const renderer::Vec3 delta{
            fragment.centre[0] - eye[0], fragment.centre[1] - eye[1], fragment.centre[2] - eye[2]
        };
        const float squared = renderer::dot(delta, delta);
        const float depth = fragment.centre[0] * m_terrain_morph_depth[0]
                            + fragment.centre[1] * m_terrain_morph_depth[1]
                            + fragment.centre[2] * m_terrain_morph_depth[2]
                            + m_terrain_morph_depth[3];
        unsigned selected = 0;
        for (unsigned lod = 1; lod <= 2; ++lod) {
            // Use camera depth for the original transition. Fully rearward fragments can cast
            // a shadow but cannot show a mesh transition, so retain distance-based LOD there.
            if (fragment.morph && depth + fragment.radius > 0.f) {
                const float threshold = fragment.distance * (lod == 1 ? 4.f : 6.f) * extended;
                if (fragment.available[lod] && depth - fragment.radius >= threshold) {
                    selected = lod;
                }
                continue;
            }
            const float margin = fragment.selected >= lod ? .95f : 1.05f;
            const float distance =
                (fragment.distance * (lod == 1 ? 4.f : 6.f) * extended * margin + fragment.radius)
                * reach;
            if (fragment.available[lod] && squared > distance * distance) {
                selected = lod;
            }
        }
        ++counts[selected];
        if (selected != fragment.selected) {
            for (const auto& binding : fragment.bindings) {
                auto& primitive = m_models[binding.model].primitives[binding.primitive];
                primitive.first_index = binding.ranges[selected].first;
                primitive.index_count = binding.ranges[selected].count;
            }
            fragment.selected = selected;
            changed = true;
        }
    }
    if (changed) {
        ++m_terrain_lod_revision;
        m_terrain_lod_active = counts[1] != 0 || counts[2] != 0;
        for (auto& cached : m_pvs_models) {
            cached.valid = false;
        }
    }
    if (!m_terrain_lods.empty()) {
        stats::gauge("terrain LOD1 fragments", static_cast<double>(counts[1]));
        stats::gauge("terrain LOD2 fragments", static_cast<double>(counts[2]));
    }
}

void LevelScene::set_terrain_morph_enabled(const renderer::Shader& shader, Layer layer) const {
    const bool terrain = layer == Layer::Terrain;
    const bool ties = layer == Layer::Ties;
    gl::glUniform1i(
        shader.uniform("terrain_morph_count"), terrain ? static_cast<int>(m_terrain_morph_count) : 0
    );
    gl::glUniform1i(
        shader.uniform("tie_morph_count"), ties ? static_cast<int>(m_tie_morph_count) : 0
    );
    if (shader.uniform("terrain_morph_records") >= 0) {
        constexpr int unit = 30;
        if (ties && m_tie_morph_count) {
            m_tie_morph_records.bind(unit);
        } else {
            m_terrain_morph_records.bind(unit);
        }
        gl::glActiveTexture(gl::GL_TEXTURE0);
    }
}

void LevelScene::bind_terrain_morph(const renderer::Shader& shader, Layer layer) const {
    if (shader.uniform("terrain_morph_count") < 0 && shader.uniform("tie_morph_count") < 0) {
        return;
    }
    constexpr int unit = 30;
    gl::glUniform1i(shader.uniform("terrain_morph_records"), unit);
    gl::glUniform1i(shader.uniform("terrain_morph_first"), static_cast<int>(m_terrain_morph_first));
    gl::glUniform4fv(shader.uniform("terrain_morph_depth"), 1, m_terrain_morph_depth.data());
    gl::glUniform1f(shader.uniform("terrain_morph_scale"), m_terrain_morph_scale);
    gl::glUniform1i(shader.uniform("tie_morph_first"), static_cast<int>(m_tie_morph_first));
    gl::glUniform1f(shader.uniform("tie_morph_scale"), m_tie_morph_scale);
    set_terrain_morph_enabled(shader, layer);
}

}  // namespace openrac::scene
