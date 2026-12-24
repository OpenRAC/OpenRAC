// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LevelScene's instances, part of level_renderer.h: grouping a layer's instances by model into
// instanced draws with their culling bounds, the ties and shrubs the game moves, hides or relights
// each tick, the shrubs' fading and billboards, and the mobys' joint palette texture.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "assets/geometry/shrub_lighting.h"
#include "common/float_encoding.h"
#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/gl_world.h"
#include "renderer_shaders.h"
#include "scene/hero_shadow.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"
#include "scene/moby_passes.h"
#include "scene/shadow_atlas.h"
#include "scene/terrain_chunk.h"
#include "scene_shaders.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {
using namespace openrac::gl;
using namespace render_detail;

// Points attribute 0 of the bound vertex array at the positions: the tight buffer of their own
// (vertex-position-stream), so that depth-only passes and a tile GPU's binning read 12 bytes a
// vertex, or the wide vertex.
void LevelScene::point_positions(const MeshBuffers& buffers) const {
    // The tight position buffer, when made and the option is on; else the wide vertex.
    if (m_position_stream) {
        glBindBuffer(GL_ARRAY_BUFFER, buffers.positions);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), offset(0));
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, buffers.vertices);
        glVertexAttribPointer(
            0,
            3,
            GL_FLOAT,
            GL_FALSE,
            sizeof(SurfaceVertex),
            offset(offsetof(SurfaceVertex, position))
        );
    }
}

// Follows vertex-position-stream when it is switched while a level is loaded (the Graphics sweep,
// the equivalence test): every vertex array made so far is pointed again.
void LevelScene::sync_position_stream() {
    const bool wanted =
        m_positions != 0
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VertexPositionStream);

    // Nothing to do while the option matches what the vertex arrays already read.
    if (wanted == m_position_stream) {
        return;
    }

    m_position_stream = wanted;
    const auto point = [this](unsigned vao, std::uint32_t model) {
        // A group not made yet (an empty compact list, say) has no vertex array to point.
        if (vao != 0) {
            glBindVertexArray(vao);
            point_positions(buffers_of(model));
        }
    };

    // Every vertex array made so far: the drawn groups and the idle ones kept for reuse.
    for (const auto* all : {&m_groups, &m_idle}) {
        // One list of groups per layer.
        for (const auto& groups : *all) {
            // A group has up to three vertex arrays: its own and its PVS and camera survivor lists.
            for (const Group& g : groups) {
                point(g.vao, g.model);
                point(g.camera_vao, g.model);
                point(g.pvs_vao, g.model);
            }
        }
    }

    point(m_shadow_compact.vao, m_shadow_compact.model);

    // Each chunk's compact shadow vertex array too.
    for (const Group& compact : m_chunk_shadow_compact) {
        point(compact.vao, compact.model);
    }

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

// The buffers a model's vertex arrays read: those of its chunk when add_loaded_models added it,
// else the level's.
LevelScene::MeshBuffers LevelScene::buffers_of(std::uint32_t model) const {
    // A model added in a chunk reads that chunk's buffers (chunk numbers count from 1).
    if (model < m_model_chunk.size() && m_model_chunk[model] != 0) {
        return m_chunks[m_model_chunk[model] - 1];
    }

    return {m_vertices, m_positions, m_indices, 0, m_vertex_count, m_index_buffer_words};
}

// The compact vertex array shadow casting fills with a group's surviving instances, one for the
// level's buffers and one for each chunk's (a vertex array reads one set of buffers).
LevelScene::Group& LevelScene::shadow_compact_of(std::uint32_t model) {
    // A model added in a chunk shares its chunk's compact vertex array.
    if (model < m_model_chunk.size() && m_model_chunk[model] != 0) {
        m_chunk_shadow_compact.resize(m_chunks.size());
        return m_chunk_shadow_compact[m_model_chunk[model] - 1];
    }

    return m_shadow_compact;
}

// The instance attributes, from the bound instance buffer, one step per instance: the matrix's
// four columns, the tint, palette, light set, and moby light and ambient.
void LevelScene::point_instance_attributes() {
    constexpr auto kInstanceStride = static_cast<GLsizei>(sizeof(InstanceData));

    // The instance matrix takes four attributes, one column each.
    for (GLuint column = 0; column < 4; ++column) {
        glEnableVertexAttribArray(4 + column);
        glVertexAttribPointer(
            4 + column,
            4,
            GL_FLOAT,
            GL_FALSE,
            kInstanceStride,
            offset(std::size_t{column} * 4 * sizeof(float))
        );
        glVertexAttribDivisor(4 + column, 1);
    }

    glEnableVertexAttribArray(8);
    glVertexAttribPointer(
        8, 4, GL_HALF_FLOAT, GL_FALSE, kInstanceStride, offset(offsetof(InstanceData, tint))
    );
    glVertexAttribDivisor(8, 1);
    glEnableVertexAttribArray(9);
    glVertexAttribPointer(
        9, 1, GL_FLOAT, GL_FALSE, kInstanceStride, offset(offsetof(InstanceData, palette))
    );
    glVertexAttribDivisor(9, 1);
    glEnableVertexAttribArray(13);
    glVertexAttribPointer(
        13, 1, GL_FLOAT, GL_FALSE, kInstanceStride, offset(offsetof(InstanceData, lights))
    );
    glVertexAttribDivisor(13, 1);
    glEnableVertexAttribArray(14);
    glVertexAttribPointer(
        14, 4, GL_FLOAT, GL_FALSE, kInstanceStride, offset(offsetof(InstanceData, moby_light))
    );
    glVertexAttribDivisor(14, 1);
    glEnableVertexAttribArray(15);
    glVertexAttribPointer(
        15, 4, GL_FLOAT, GL_FALSE, kInstanceStride, offset(offsetof(InstanceData, moby_ambient))
    );
    glVertexAttribDivisor(15, 1);
}

// A class model's vertex array: its vertices and indices (the level's, or its chunk's), and an
// instance buffer of its own (empty until fill_group).
LevelScene::Group LevelScene::make_group(std::uint32_t model) {
    Group g;

    g.model = model;
    const MeshBuffers buffers = buffers_of(model);

    glGenVertexArrays(1, &g.vao);
    glBindVertexArray(g.vao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers.indices);
    constexpr auto kStride = static_cast<GLsizei>(sizeof(SurfaceVertex));
    constexpr auto kSkinStride = static_cast<GLsizei>(sizeof(SkinVertex));
    const auto skin_offset = buffers.vertex_count * sizeof(SurfaceVertex);

    glEnableVertexAttribArray(0);
    point_positions(buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers.vertices);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(
        1, 3, GL_FLOAT, GL_FALSE, kStride, offset(offsetof(SurfaceVertex, normal))
    );
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, kStride, offset(offsetof(SurfaceVertex, uv)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(
        3, 4, GL_FLOAT, GL_FALSE, kStride, offset(offsetof(SurfaceVertex, colour))
    );
    glEnableVertexAttribArray(12);
    glVertexAttribPointer(
        12, 1, GL_FLOAT, GL_FALSE, kStride, offset(offsetof(SurfaceVertex, light_slot))
    );
    glEnableVertexAttribArray(10);
    glVertexAttribIPointer(10, 4, GL_UNSIGNED_BYTE, kSkinStride, offset(skin_offset));
    glEnableVertexAttribArray(11);
    glVertexAttribPointer(
        11, 4, GL_FLOAT, GL_FALSE, kSkinStride, offset(skin_offset + offsetof(SkinVertex, weights))
    );
    glGenBuffers(1, &g.instances);
    glBindBuffer(GL_ARRAY_BUFFER, g.instances);
    point_instance_attributes();

    return g;
}

// A group's instances, sent to its buffer. `usage`: GL_STATIC_DRAW for the level's own, sent once;
// GL_STREAM_DRAW for the live ones, sent again every frame (the driver then gives the buffer new
// storage rather than wait for the frame still drawing from the old one).
void LevelScene::fill_group(Group& g, const std::vector<InstanceData>& list, unsigned usage) {
    g.count = static_cast<int>(list.size());
    g.no_script_emission = std::all_of(list.begin(), list.end(), [](const InstanceData& instance) {
        return instance.moby_light[3] >= -0.5f;
    });
    if (g.blend != 0 && !list.empty()) {
        std::uint16_t low = 0x7c00u;
        std::uint16_t high = 0;
        for (const auto& instance : list) {
            const auto alpha = instance.tint[3];
            // Negative and non-finite half-floats have no useful conservative bound.
            if (alpha >= 0x7c00u) {
                high = 0x7c00u;
                break;
            }
            low = std::min(low, alpha);
            high = std::max(high, alpha);
        }
        // Decode just the bounds. Positive finite half-floats compare in encoded order.
        const auto decode = [](std::uint16_t alpha) {
            const int exponent = (alpha >> 10) & 31;
            const int mantissa = alpha & 1023;
            return exponent == 0 ? std::ldexp(float(mantissa), -24)
                                 : std::ldexp(float(1024 + mantissa), exponent - 25);
        };
        g.tint_alpha = high >= 0x7c00u ? std::array{0.f, std::numeric_limits<float>::infinity()}
                                       : std::array{decode(low), decode(high)};
    }

    glBindBuffer(GL_ARRAY_BUFFER, g.instances);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(list.size() * sizeof(InstanceData)),
        list.data(),
        usage
    );
}

// Returns whether every instance of `instances` is opaque and lit as scenery, so that the opaque
// shadow shader (no texture, no discard) may draw the group's opaque faces.
bool LevelScene::solid_shadow_instances(const std::vector<InstanceData>& instances) {
    return std::all_of(instances.begin(), instances.end(), [](const InstanceData& data) {
        // Positive finite half-floats compare in their encoded order.
        return data.tint[3] >= 0x3c00u && data.tint[3] < 0x7c00u && data.moby_light[3] <= 0.5f;
    });
}

// Returns OPENRAC_MOBY_SPHERE_CULL_OFF's switch: animated mobys left unbounded.
bool LevelScene::moby_sphere_culling_off() {
    static const bool& off = stats::probe(
        "OPENRAC_MOBY_SPHERE_CULL_OFF",
        "Profiling reference: leave animated mobys unbounded (next upload)"
    );

    return off;
}

// Returns whether the palette texture's texels `sent` (`texels` of them) are `matrices` followed
// by zeros, bit for bit: what set_palette would send again.
bool LevelScene::same_palette(
    const std::vector<JointColumns>& matrices,
    const std::vector<JointColumns>& sent,
    std::size_t texels
) {
    // Another size: another texture's worth.
    if (sent.size() != texels || matrices.size() > texels) {
        return false;
    }

    const std::size_t bytes = matrices.size() * sizeof(JointColumns);

    // The joints themselves.
    if (std::memcmp(matrices.data(), sent.data(), bytes) != 0) {
        return false;
    }

    // The rest of the last row, zeros when it was sent.
    const JointColumns zero{};

    return std::all_of(
        sent.begin() + static_cast<std::ptrdiff_t>(matrices.size()),
        sent.end(),
        [&](const JointColumns& texel) {
            // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): the bits sent, on purpose
            return std::memcmp(&texel, &zero, sizeof(zero)) == 0;
        }
    );
}

// Returns the key build_groups groups `instance` by: its class model, its blend and whether it
// is a gameplay subject and casts the hero's shadow.
std::uint32_t LevelScene::group_key(const Instance& instance) {
    return instance.model << 6 | (instance.floats_on_water ? 32u : 0u)
           | (instance.gameplay_essential ? 16u : 0u)
           | (static_cast<std::uint32_t>(instance.blend & 7) << 1)
           | (instance.hero_shadow_caster ? 1u : 0u);
}

const std::vector<Instance>& LevelScene::with_fade_depth(
    const std::vector<Instance>& instances, std::vector<Instance>& out
) {
    // No copy to add: the caller's list as it is, with nothing copied.
    if (std::ranges::none_of(instances, [](const Instance& i) { return i.fades_whole; })) {
        // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter): callers pass a list they hold
        return instances;
    }

    out.clear();
    out.reserve(instances.size() + 1);

    // Copy the list, putting a depth-only copy before each instance that fades whole.
    for (const Instance& instance : instances) {
        // Its depth copy plays no other role: no shadow, rim or motion history.
        if (instance.fades_whole) {
            Instance& depth = out.emplace_back(instance);

            depth.blend = 6;
            depth.tint[3] = 1.0f;
            depth.fades_whole = false;
            depth.hero_shadow_caster = false;
            depth.hero_shadow_anchor = false;
            depth.gameplay_essential = false;
            depth.temporal_id = 0;
        }

        out.push_back(instance);
    }

    return out;
}

bool LevelScene::single_joint_candidate(const Instance& instance) const {
    return instance.palette >= 0 && instance.model < m_models.size()
           && m_models[instance.model].single_joint >= 0 && !instance.hero
           && !instance.hero_shadow_caster && !instance.ship_shadow_part
           && !instance.floats_on_water && !instance.mod_material && m_lighting
           && m_lighting->enhanced_materials_enabled();
}

// Returns `instance` as the vertex shader's per-instance attributes take it.
LevelScene::InstanceData LevelScene::instance_data(const Instance& instance) const {
    InstanceData data{};

    std::copy(instance.matrix.begin(), instance.matrix.end(), data.matrix);
#if defined(__aarch64__)
    // AArch64 converts all four RGBA components in one vector instruction.
    vst1_u16(data.tint, vreinterpret_u16_f16(vcvt_f16_f32(vld1q_f32(instance.tint.data()))));
#else
    for (std::size_t i = 0; i < instance.tint.size(); ++i) {
        data.tint[i] = static_cast<std::uint16_t>(
            float_encoding::pack_small_float(instance.tint[i], 10, true)
        );
    }
#endif
    data.palette = static_cast<float>(instance.palette);
    // A rigid sole joint can be applied once to the instance matrix, instead of every vertex
    // of every pass. The original palette and instance remain available to picking and motion.
    if (single_joint_candidate(instance)) {
        const int joint = m_models[instance.model].single_joint;
        if (std::size_t(instance.palette) + std::size_t(joint) < m_palette_data.size()) {
            const auto& bone = m_palette_data[std::size_t(instance.palette) + std::size_t(joint)];
            const renderer::Vec3 x{bone[0], bone[1], bone[2]};
            const renderer::Vec3 y{bone[4], bone[5], bone[6]};
            const renderer::Vec3 z{bone[8], bone[9], bone[10]};
            constexpr float error = 1e-4f;
            // Skinning transforms normals as a direction, so folding is equivalent for a
            // unit-length orthogonal bone basis only.
            if (bone[3] == 0.f && bone[7] == 0.f && bone[11] == 0.f && bone[15] == 1.f
                && std::abs(renderer::dot(x, x) - 1.f) < error
                && std::abs(renderer::dot(y, y) - 1.f) < error
                && std::abs(renderer::dot(z, z) - 1.f) < error
                && std::abs(renderer::dot(x, y)) < error && std::abs(renderer::dot(x, z)) < error
                && std::abs(renderer::dot(y, z)) < error) {
                const auto matrix = renderer::multiply(instance.matrix, bone);
                std::copy(matrix.begin(), matrix.end(), data.matrix);
                data.palette = -1.f;
            }
        }
    }
    data.lights = static_cast<float>(pack_moby_lights(instance.lights, instance.mod_material));
    std::copy(instance.moby_light.begin(), instance.moby_light.end(), data.moby_light);
    std::copy(instance.moby_ambient.begin(), instance.moby_ambient.end(), data.moby_ambient);

    return data;
}

// Pads a trusted `bounds` a little, more far from the origin, so float error never culls it.
void LevelScene::pad_bounds(CasterBounds& bounds) {
    // Pad a trusted box a little, more far from the origin, so float error never culls it.
    if (bounds.valid) {
        // The pad grows with the coordinate's size, as float error does.
        for (int k = 0; k < 3; ++k) {
            const float pad =
                .001f + 1e-6f * std::max(std::abs(bounds.low[k]), std::abs(bounds.high[k]));
            bounds.low[k] -= pad;
            bounds.high[k] += pad;
        }
    }
}

// Grows `bounds` of a floating object anchored at `anchor` to cover any rigid tilt about the
// anchor, plus the maximum wave height.
void LevelScene::float_bounds(CasterBounds& bounds, const renderer::Vec3& anchor) {
    // Enclose any rigid tilt about the anchor, plus the maximum wave height.
    float radius_squared = 0;

    // The farthest the box reaches from the anchor, on any axis.
    for (int k = 0; k < 3; ++k) {
        const float extent =
            std::max(std::abs(bounds.low[k] - anchor[k]), std::abs(bounds.high[k] - anchor[k]));
        radius_squared += extent * extent;
    }

    const float radius = std::sqrt(radius_squared);

    // A cube around the anchor of that radius, one unit taller for the waves.
    for (int k = 0; k < 3; ++k) {
        const float extent = radius + (k == 2 ? 1.f : 0.f);

        bounds.low[k] = anchor[k] - extent;
        bounds.high[k] = anchor[k] + extent;
    }
}

// Returns the world bounds of one instance of `shape` with `data`: the shape's box through the
// instance's matrix for a rigid mesh, its world `sphere` for an animated one (unless `sphere_off`),
// padded; invalid (unbounded) when either cannot be trusted.
LevelScene::CasterBounds LevelScene::instance_bounds(
    const Model& shape,
    const InstanceData& data,
    const std::array<float, 4>& sphere,
    bool sphere_off,
    bool floats_on_water
) {
    CasterBounds bounds;

    bounds.low.fill(3e38f);
    bounds.high.fill(-3e38f);
    bounds.valid = data.palette < 0 && shape.min[0] <= shape.max[0];
    renderer::Mat4 matrix;

    std::copy_n(data.matrix, 16, matrix.begin());
    bounds.valid &= matrix[3] == 0 && matrix[7] == 0 && matrix[11] == 0 && matrix[15] == 1;

    // Bound the box's eight corners through the matrix, while it is still trusted.
    for (int corner = 0; corner < 8 && bounds.valid; ++corner) {
        const auto p = renderer::transform_point(
            matrix,
            {(corner & 1) ? shape.max[0] : shape.min[0],
             (corner & 2) ? shape.max[1] : shape.min[1],
             (corner & 4) ? shape.max[2] : shape.min[2]}
        );

        // Grow the world box by this corner, and drop it if the box or the corner is not finite.
        for (int k = 0; k < 3; ++k) {
            bounds.valid &= std::isfinite(p[k]) && shape.min[k] <= shape.max[k];
            bounds.low[k] = std::min(bounds.low[k], p[k]);
            bounds.high[k] = std::max(bounds.high[k], p[k]);
        }
    }

    // A live moby (not a UI one) uses the world sphere the game gives it, since it animates.
    if (data.palette >= 0 && !sphere_off && data.moby_light[3] <= 1.5f) {
        bounds.valid = sphere[3] > 0 && std::all_of(sphere.begin(), sphere.end(), [](float x) {
                           return std::isfinite(x);
                       });

        // The sphere's box, dropped if any side is not finite.
        for (int k = 0; k < 3 && bounds.valid; ++k) {
            bounds.low[k] = sphere[k] - sphere[3];
            bounds.high[k] = sphere[k] + sphere[3];
            bounds.valid &= std::isfinite(bounds.low[k]) && std::isfinite(bounds.high[k]);
        }
    }

    pad_bounds(bounds);

    // A floating object bobs and tilts on the water, so its box grows to cover that.
    if (floats_on_water && bounds.valid) {
        float_bounds(bounds, {data.matrix[12], data.matrix[13], data.matrix[14]});
    }

    return bounds;
}

// Returns `bounds` as the GPU culling takes them, with the instance's PVS word and its flags
// (valid box, UI layer).
renderer::GpuCullBounds LevelScene::gpu_cull_bounds(
    const CasterBounds& bounds, const InstanceData& data, std::uint16_t occlusion
) {
    return {
        bounds.low,
        bounds.high,
        occlusion,
        (bounds.valid ? 1u : 0u) | (data.moby_light[3] > 1.5f ? 2u : 0u)
    };
}

std::size_t LevelScene::group_instances(const std::vector<Instance>& instances) {
    // Instances grouped by class model and blend (Instance::blend), in first-seen order. The lists
    // are kept between calls (a live layer is grouped again every frame).
    for (auto& group : m_grouping) {
        group.instances.clear();
        group.floating_ids.clear();
        group.spheres.clear();
        group.occlusion.clear();
    }

    std::size_t used = 0;

    m_group_of_key.clear();

    // Each instance into the list of its key, a new list for a key not seen yet (first-seen order).
    for (const Instance& instance : instances) {
        const std::uint32_t key = group_key(instance);

        const auto [found, fresh] = m_group_of_key.try_emplace(key, used);
        const std::size_t at = found->second;

        // A key not seen yet this call: the next list, made the first time it is needed.
        if (fresh) {
            // The lists are kept between calls; a new one is made only past the kept ones.
            if (used == m_grouping.size()) {
                m_grouping.emplace_back();
            }

            m_grouping[used++].key = key;
        }

        m_grouping[at].instances.push_back(instance_data(instance));

        // Floating instances also keep their ids, for the water's per-object state.
        if (instance.floats_on_water) {
            m_grouping[at].floating_ids.push_back(instance.temporal_id);
        }

        m_grouping[at].spheres.push_back(instance.world_sphere);
        m_grouping[at].occlusion.push_back(instance.occlusion);
    }

    return used;
}

LevelScene::Group LevelScene::take_group(Layer layer, std::uint32_t model) {
    auto& idle = m_idle[static_cast<std::size_t>(layer)];

    // A live layer draws the same classes frame after frame: each keeps its vertex array and
    // buffer, and only the instances are sent again.
    auto kept =
        std::find_if(idle.begin(), idle.end(), [&](const Group& g) { return g.model == model; });

    // No idle group of this model: a new one.
    if (kept == idle.end()) {
        return make_group(model);
    }

    Group g = std::move(*kept);

    // Fill the hole with the last idle group, so the list stays packed.
    if (kept != idle.end() - 1) {
        *kept = std::move(idle.back());
    }

    idle.pop_back();

    return g;
}

void LevelScene::build_groups(Layer layer, const std::vector<Instance>& instances, bool live) {
    const bool sphere_off = moby_sphere_culling_off();
    const std::size_t used = group_instances(instances);
    auto& groups = m_groups[static_cast<std::size_t>(layer)];

    // Each list becomes a group: a kept vertex array of the same model, or a new one.
    for (std::size_t i = 0; i < used; ++i) {
        const auto& list = m_grouping[i];
        Group g = take_group(layer, list.key >> 6);

        g.blend = static_cast<int>((list.key >> 1) & 7);
        g.hero_shadow_caster = (list.key & 1) != 0;
        g.gameplay_essential = (list.key & 16) != 0;
        g.floats_on_water = (list.key & 32) != 0;
        fill_group(g, list.instances, live ? GL_STREAM_DRAW : GL_STATIC_DRAW);
        g.cpu_instances = list.instances;
        g.floating_ids = list.floating_ids;
        g.shadow_solid_instances = solid_shadow_instances(g.cpu_instances);
        g.camera_valid = false;
        g.pvs_valid = false;
        g.occlusion = list.occlusion;
        set_caster_bounds(g, list.spheres, sphere_off);
        set_shadow_geometry_bounds(g, layer);
        // Aggregate the same conservative bounds used by per-instance tests. Animated scenery
        // and live world mobys rebuild them with their current poses. UI mobys bypass culling.
        const bool world_mobys =
            layer == Layer::Mobys
            && std::none_of(g.cpu_instances.begin(), g.cpu_instances.end(), [](const auto& data) {
                   return data.moby_light[3] > 1.5f;
               });
        merge_group_box(g, !live || layer == Layer::Animated || world_mobys);

#if defined(OPENRAC_VULKAN)
        // A static group's instances change only when the layer is set again: registered then, a
        // view's GPU batch of them sends only the view (gpu-resident-instances, RENDER_PERF.md).
        if (!live && gl::is_vulkan()
            && renderer::render_opt::enabled(renderer::render_opt::Opt::GpuResidentInstances)) {
            vkgl::gpu_register_instances(g.instances, g.gpu_bounds);
        }
#endif

        groups.push_back(std::move(g));
    }

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void LevelScene::set_caster_bounds(
    Group& g, const std::vector<std::array<float, 4>>& spheres, bool sphere_off
) const {
    g.caster_bounds.clear();
    g.gpu_bounds.clear();
    g.caster_bounds.reserve(g.cpu_instances.size());
    const bool native_gpu_bounds = gl::is_vulkan();

    // The Vulkan backend culls on the GPU from bounds of its own form.
    if (native_gpu_bounds) {
        g.gpu_bounds.reserve(g.cpu_instances.size());
    }

    // Rigid meshes keep their tighter native boxes. Animated meshes use the
    // game's current world sphere, never their bind-pose box. Missing or
    // malformed spheres remain unbounded. Refresh on every instance upload.
    for (std::size_t n = 0; n < g.cpu_instances.size(); ++n) {
        const CasterBounds bounds = instance_bounds(
            m_models[g.model], g.cpu_instances[n], spheres[n], sphere_off, g.floats_on_water
        );
        g.caster_bounds.push_back(bounds);

        // The GPU culler's copy of the same box.
        if (native_gpu_bounds) {
            g.gpu_bounds.push_back(gpu_cull_bounds(bounds, g.cpu_instances[n], g.occlusion[n]));
        }
    }
}

void LevelScene::set_shadow_geometry_bounds(Group& g, Layer layer) const {
    g.shadow_geometry_bounds.clear();

    // A lone static instance gets a box per shadow geometry chunk, to cull chunks by cascade.
    if (layer != Layer::Mobys && g.cpu_instances.size() == 1 && !g.floats_on_water) {
        // Each chunk's box through the instance's matrix, unbounded if the chunk has none.
        for (const auto& chunk : m_shadow_geometry[m_opaque[g.model]]) {
            Model shape;

            shape.min = chunk.low;
            shape.max = chunk.high;
            auto bound = instance_bounds(shape, g.cpu_instances[0], {}, true, false);

            bound.valid &= chunk.bounded;
            g.shadow_geometry_bounds.push_back(bound);
        }
    }
}

void LevelScene::merge_group_box(Group& g, bool may_bound) {
    g.bounded = false;

    // Groups whose instances all have trusted boxes get a group box.
    if (may_bound
        && std::all_of(g.caster_bounds.begin(), g.caster_bounds.end(), [](const CasterBounds& b) {
               return b.valid;
           })) {
        constexpr float kHuge = 3.0e38f;

        g.low = {kHuge, kHuge, kHuge};
        g.high = {-kHuge, -kHuge, -kHuge};

        // Merge every instance's box into the group's.
        for (const auto& bound : g.caster_bounds) {
            // Grow the group box on each axis.
            for (int k = 0; k < 3; ++k) {
                g.low[k] = std::min(g.low[k], bound.low[k]);
                g.high[k] = std::max(g.high[k], bound.high[k]);
            }
        }

        g.bounded = g.count > 0;
    }
}

renderer::GpuInstanceBatch LevelScene::gpu_batch(
    const Group& group, const renderer::GpuCullView& view
) {
    static_assert(sizeof(InstanceData) == 112);
#if defined(OPENRAC_VULKAN)
    return vkgl::gpu_instances(group.instances, group.gpu_bounds, view);
#else
    (void)group;
    (void)view;
    return {};
#endif
}

void LevelScene::submit_instances(
    renderer::GpuInstanceBatch batch, unsigned first, unsigned count, int instances, int short_base
) {
    // The settings sweep's experiment: the draw is kept, its triangles are not.
    if (m_sweep_one_triangle) {
        count = std::min(count, 3u);
    }
#if defined(OPENRAC_VULKAN)
    // A GPU-culled batch draws through the Vulkan backend's indirect stream.
    if (batch) {
        // A batch from an older frame can no longer be drawn; that is a hard error.
        if (!vkgl::draw_gpu_instances(
                batch, first, count, short_base >= 0, std::max(short_base, 0)
            )) {
            throw std::runtime_error("GPU instance batch expired before draw submission");
        }

        return;
    }
    if (short_base >= 0) {
        if (!vkgl::draw_short_indexed_instances(first, count, instances, short_base)) {
            throw std::runtime_error("16-bit Vulkan instance draw could not be recorded");
        }
        return;
    }
#else
    (void)batch;
    (void)short_base;
#endif
    glDrawElementsInstanced(
        GL_TRIANGLES,
        static_cast<GLsizei>(count),
        GL_UNSIGNED_INT,
        offset(first * sizeof(std::uint32_t)),
        instances
    );
}

void LevelScene::set_variants(const TextureVariants& numbers) {
    // Each texture the game swaps.
    for (std::size_t i = 0; i < m_swaps.size(); ++i) {
        const TextureSwap& swap = m_swaps[i];
        const int number = numbers[i];

        // A level without the texture, or a picture it does not have, keeps the one bound.
        if (swap.image < 0 || number < 0
            || static_cast<std::size_t>(number) >= swap.variants.size()) {
            continue;
        }

        auto& texture = m_textures[static_cast<std::size_t>(swap.image)];
        const auto selected = swap.variants[static_cast<std::size_t>(number)];

        // What was drawn with the old picture is out of date.
        if (texture != selected) {
            texture = selected;
            ++m_static_generation;
        }
    }
}

void LevelScene::set_instances(Layer layer, const std::vector<Instance>& source) {
#ifdef OPENRAC_LIGHT_AUTHORING
    // The lighting hook sees every instance, including the light-only ones.
    if (m_lighting) {
        m_lighting->prepare_instances(layer, source);
    }

    std::vector<Instance> drawable;

    const bool has_emitters =
        std::any_of(source.begin(), source.end(), [](const auto& i) { return i.lighting_only; });

    // Light-only instances (emitters) feed the lighting but are not drawn.
    if (has_emitters) {
        std::copy_if(source.begin(), source.end(), std::back_inserter(drawable), [](const auto& i) {
            return !i.lighting_only;
        });
    }

    const auto& kept = has_emitters ? drawable : source;
#else
    const auto& kept = source;
#endif
    std::vector<Instance> with_depth;
    const auto& instances = layer == Layer::Mobys ? with_fade_depth(kept, with_depth) : kept;

    // The animated-scenery pass submits an empty layer even in levels without
    // animated scenery. No casters changed when that layer was already empty.
    // Removing a nonempty layer must still rebuild it and invalidate cached depth.
    if (layer != Layer::Mobys && instances.empty()
        && m_groups[static_cast<std::size_t>(layer)].empty()) {
        return;
    }

    // The CPU time of handing the scene a layer's instances (the moby layer's, every frame).
    const stats::Scope pass(layer == Layer::Mobys ? "moby instances" : "layer instances");

    m_camera_visibility[static_cast<std::size_t>(layer)].recording = 0;

    // Find the ship's hull, the hero's wetness and the hero's centre among the mobys.
    if (layer == Layer::Mobys) {
        if (std::ranges::any_of(instances, [this](const Instance& i) {
                return single_joint_candidate(i);
            })) {
            m_folded_moby_source = instances;
        } else {
            m_folded_moby_source.clear();
        }
        find_ship_hull(instances);
        find_hero(instances);
        find_uv_scrolls(instances);
    }

    // Static instances set again: the static shadow cache's cascades no longer hold them.
    if (layer != Layer::Mobys) {
        ++m_static_generation;
    }

    // The same mobys in the same order as the last time (between two ticks, or a tick that changed
    // no membership): their poses are written into the groups they are in (moby-pose-in-place).
    if (layer == Layer::Mobys
        && renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
        && rewrite_mobys(instances)) {
        return;
    }

    regroup_layer(layer, instances);
}

void LevelScene::find_ship_hull(const std::vector<Instance>& instances) {
    m_ship_shadow_sphere.reset();
    bool has_hull = false;
    renderer::Vec3 ship_low{3e38f, 3e38f, 3e38f};
    renderer::Vec3 ship_high{-3e38f, -3e38f, -3e38f};

    // The ship's shadow parts that cast the hero's shadow make up its hull box.
    for (const auto& instance : instances) {
        // Only ship parts of the hero's shadow with a model are in the hull.
        if (!instance.ship_shadow_part || !instance.hero_shadow_caster
            || instance.model >= m_models.size()) {
            continue;
        }

        auto data = instance_data(instance);

        data.palette = -1;  // The hull parts require their own transformed model bounds.
        const auto bounds = instance_bounds(m_models[instance.model], data, {}, true, false);

        // A part with no trusted box is left out of the hull.
        if (!bounds.valid) {
            continue;
        }

        has_hull |= instance.ship_shadow_anchor;

        // Grow the hull box by this part.
        for (unsigned axis = 0; axis < 3; ++axis) {
            ship_low[axis] = std::min(ship_low[axis], bounds.low[axis]);
            ship_high[axis] = std::max(ship_high[axis], bounds.high[axis]);
        }
    }

    // With the anchor part among them, the hull becomes a sphere around its box.
    if (has_hull) {
        renderer::Vec3 centre;
        renderer::Vec3 half;

        // The box's centre and half size on each axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            centre[axis] = (ship_low[axis] + ship_high[axis]) * .5f;
            half[axis] = (ship_high[axis] - ship_low[axis]) * .5f;
        }

        m_ship_shadow_sphere =
            std::array{centre[0], centre[1], centre[2], std::sqrt(renderer::dot(half, half))};
    }
}

void LevelScene::find_uv_scrolls(const std::vector<Instance>& instances) {
    std::fill(m_uv_scroll.begin(), m_uv_scroll.end(), std::array<float, 2>{});

    // Each scrolled instance gives its model's scroll; a class's instances all share one.
    for (const auto& instance : instances) {
        // An instance with no scroll leaves its model as it is.
        if (instance.uv_scroll[0] == 0.0f && instance.uv_scroll[1] == 0.0f) {
            continue;
        }

        // The table grows to the highest model scrolled.
        if (instance.model >= m_uv_scroll.size()) {
            m_uv_scroll.resize(instance.model + 1);
        }

        m_uv_scroll[instance.model] = instance.uv_scroll;
    }
}

void LevelScene::find_hero(const std::vector<Instance>& instances) {
    m_wetness_hero.reset();

    // The hero's anchor instance is what the wetness follows.
    for (const auto& instance : instances) {
        // The first anchor found is the hero.
        if (instance.hero_shadow_anchor) {
            m_wetness_hero = instance;
            break;
        }
    }

    m_hero_centre.reset();

    // Failing an anchor, the first visible, non-UI hero shadow caster gives the hero's centre.
    for (const auto& instance : instances) {
        // A ship part, a UI instance or an invisible one is not the hero.
        if (instance.hero_shadow_caster && !instance.ship_shadow_part
            && instance.moby_light[3] < 1.5f && instance.tint[3] > 0) {
            m_hero_centre =
                renderer::Vec3{instance.matrix[12], instance.matrix[13], instance.matrix[14]};
            break;
        }
    }

    // The body remains the projection anchor even when equipment is submitted first.
    for (const auto& instance : instances) {
        // The anchor instance itself, when it casts the hero's shadow.
        if (instance.hero_shadow_anchor && instance.hero_shadow_caster) {
            m_hero_centre =
                renderer::Vec3{instance.matrix[12], instance.matrix[13], instance.matrix[14]};
            break;
        }
    }
}

void LevelScene::regroup_layer(Layer layer, const std::vector<Instance>& instances) {
    auto& groups = m_groups[static_cast<std::size_t>(layer)];
    auto& idle = m_idle[static_cast<std::size_t>(layer)];

    idle.insert(
        idle.end(), std::make_move_iterator(groups.begin()), std::make_move_iterator(groups.end())
    );
    groups.clear();
    // A static layer set again (choose_scenery) keeps its bounds and resident instances.
    build_groups(layer, instances, layer == Layer::Mobys);

    // The moby groups as build_groups made them: where each instance went, for the next call.
    if (layer == Layer::Mobys) {
        remember_mobys(instances);
    }
}

bool LevelScene::choose_replayed_shrubs(Scenery& scenery) const {
    bool changed = false;

    // With ShrubProc replayed, a shrub is drawn whole when its mesh alpha is 0x80 (opaque).
    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        const std::uint8_t drawn = m_shrub_draws[i].mesh == 0x80 ? 1 : 0;

        changed = changed || scenery.drawn[i] != drawn;
        scenery.drawn[i] = drawn;
    }

    return changed;
}

bool LevelScene::choose_by_distance(
    Scenery& scenery, bool first, const renderer::Vec3& eye, float scale, float reach
) {
    constexpr float kLeaveMargin = 8.0f;  // game units past its distance before one is left out
    bool changed = false;

    // Each instance is kept by its distance from the eye, with a margin to leave.
    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        const Vec3& centre = scenery.centres[i];
        const Vec3 to{centre[0] - eye[0], centre[1] - eye[1], centre[2] - eye[2]};
        const bool was = !first && scenery.drawn[i] != 0;
        // Squared, so that the test needs no root: limit and limit + margin, both positive.
        const float limit = scenery.distances[i] * scale * reach;
        const float reach_to = was ? limit + kLeaveMargin : limit;
        const float away = to[0] * to[0] + to[1] * to[1] + to[2] * to[2];

        const bool shown =
            limit > 0.0f && (was ? away <= reach_to * reach_to : away < reach_to * reach_to);
        const std::uint8_t drawn = shown ? 1 : 0;

        changed = changed || scenery.drawn[i] != drawn;
        scenery.drawn[i] = drawn;
    }

    return changed;
}

void LevelScene::choose_scenery(
    float scale,
    const renderer::Vec3& eye,
    const renderer::Mat4& projection,
    const renderer::Mat4& view
) {
    // How much farther than its depth a point in the view can be: 1 / the cosine of the view's
    // corner, from the projection's tangents. Within it, a straight-line distance below this times
    // the draw distance holds every instance the game draws.
    const float tx = projection[0] != 0.0f ? 1.0f / projection[0] : 0.0f;
    const float ty = projection[5] != 0.0f ? 1.0f / projection[5] : 0.0f;
    const float reach = std::sqrt(1.0f + tx * tx + ty * ty);
    choose_terrain_lods(eye, scale, reach, view);
    bool rebuilt = false;

    // The ties and the shrubs each choose which of their instances to draw.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        Scenery& scenery = m_scenery[k];
        const Layer layer = kSceneryLayers[k];

        if (scenery.source.empty()) {
            continue;
        }

        if (layer == Layer::Shrubs && shrub_draws_usable()) {
            const bool first = scenery.drawn.empty();
            scenery.drawn.resize(scenery.source.size(), 1);
            if (choose_replayed_shrubs(scenery) || first) {
                set_instances(layer, resident_scenery(k));
                rebuilt = true;
            }
            continue;
        }

        // Unlimited draw distance, or a game whose distance caps have not been decoded yet.
        // The authored mesh LODs can still be selected independently of those caps.
        if (!(scale > 0.0f) || scenery.distances.empty()) {
            if (layer == Layer::Ties && !m_tie_lods.empty()) {
                const bool all = scenery.drawn.size() == scenery.source.size()
                                 && std::ranges::all_of(scenery.drawn, [](std::uint8_t drawn) {
                                        return drawn != 0;
                                    });
                scenery.drawn.assign(scenery.source.size(), 1);
                if (choose_tie_lods(scenery, eye, scale) || !all) {
                    set_instances(layer, resident_scenery(k));
                    rebuilt = true;
                }
                continue;
            }
            // Only a layer a distance was in use for needs setting back.
            if (!scenery.drawn.empty()) {
                scenery.drawn.clear();
                scenery.render_models.clear();
                set_instances(layer, resident_scenery(k));
                rebuilt = true;
            }

            continue;
        }

        const bool first = scenery.drawn.empty();

        scenery.drawn.resize(scenery.source.size(), 1);
        bool changed = first;
        changed = choose_by_distance(scenery, first, eye, scale, reach) || changed;
        if (layer == Layer::Ties) {
            changed = choose_tie_lods(scenery, eye, scale) || changed;
        }

        // A layer whose drawn set did not change keeps its groups.
        if (!changed) {
            continue;
        }

        set_instances(layer, resident_scenery(k));
        rebuilt = true;
    }

    // How often the layers are grouped again (a frame's average: the share of frames).
    if (stats::enabled()) {
        stats::gauge("scenery regroups", rebuilt ? 1 : 0);
    }
}

std::vector<Instance> LevelScene::resident_scenery(std::size_t k) const {
    const Scenery& scenery = m_scenery[k];
    const MovedScenery& moved = m_moved[k];
    std::vector<Instance> resident;

    resident.reserve(scenery.source.size());

    // Keep each instance that is drawn, not moved by the game and not hidden by a mod.
    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        // An instance left out by distance, moved or swayed with the mobys, or hidden by a mod is
        // not resident.
        if ((!scenery.drawn.empty() && scenery.drawn[i] == 0)
            || (i < moved.state.size() && moved.state[i] != 0) || mod_hidden(k, i)
            || swaying(k, i)) {
            continue;
        }

        resident.push_back(scenery.source[i]);
        if (i < scenery.render_models.size()) {
            resident.back().model = scenery.render_models[i];
        }
    }

    return resident;
}

bool LevelScene::mod_hidden(std::size_t k, std::size_t i) const {
    return kSceneryLayers[k] == Layer::Ties
           && std::binary_search(
               m_mod_hidden_ties.begin(), m_mod_hidden_ties.end(), static_cast<int>(i)
           );
}

void LevelScene::move_scenery(const GameScenery& game) {
    // The ties a mod hides: the layer is grouped again when they change.
    if (game.mod_hidden_ties != m_mod_hidden_ties) {
        m_mod_hidden_ties = game.mod_hidden_ties;

        // Only the ties take mod hiding, so only they are set again.
        for (std::size_t k = 0; k < m_scenery.size(); ++k) {
            // The tie layer is set again with the new hidden list.
            if (kSceneryLayers[k] == Layer::Ties) {
                set_instances(Layer::Ties, resident_scenery(k));
            }
        }
    }

    // The terrain's occlusion words from the game's records (GameScenery::terrain_occlusion), once
    // they differ from the primitives': the cached visible lists are made again.
    if (!game.terrain_occlusion.empty()) {
        apply_terrain_occlusion(game);
    }

    m_moved_count = 0;

    // Compare each scenery layer's game matrices with the loaded ones; a layer whose states
    // changed is set again without the moved and hidden ones.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        // The layer's states changed.
        if (move_layer(k, game)) {
            set_instances(kSceneryLayers[k], resident_scenery(k));
        }
    }

    m_swaying = 0;

    // A layer is grouped again when the set of its swaying instances changes.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        // Only a change of who sways regroups the layer.
        if (sway_layer(k, game.sway[k])) {
            set_instances(kSceneryLayers[k], resident_scenery(k));
        }
    }

    flush_light_colours();
}

bool LevelScene::sway_layer(std::size_t k, const std::vector<std::array<float, 2>>& sway) {
    constexpr std::array<float, 2> kStill{};
    const std::size_t count = m_scenery[k].source.size();
    // A lean for another number of instances (an edited level) sways none.
    std::vector<std::array<float, 2>> next =
        sway.size() == count ? sway : std::vector<std::array<float, 2>>{};
    std::size_t swaying_now = 0;
    bool changed = false;

    // Count the swaying instances and see whether any started or stopped.
    for (std::size_t i = 0; i < count; ++i) {
        const bool now = i < next.size() && next[i] != kStill;

        swaying_now += now ? 1 : 0;
        changed = changed || now != swaying(k, i);
    }

    m_sway[k] = std::move(next);
    m_swaying += swaying_now;

    return changed;
}

bool LevelScene::swaying(std::size_t k, std::size_t i) const {
    return i < m_sway[k].size() && m_sway[k][i] != std::array<float, 2>{};
}

Mat4 LevelScene::swayed(std::size_t k, std::size_t i, Mat4 matrix) const {
    // An instance that does not sway keeps its matrix.
    if (!swaying(k, i)) {
        return matrix;
    }

    const auto [sx, sy] = m_sway[k][i];

    // TieProc's and ShrubProc's shear: each of the three columns' x and y move by its z times the lean.
    for (std::size_t c = 0; c < 3; ++c) {
        matrix[(c * 4) + 0] += sx * matrix[(c * 4) + 2];
        matrix[(c * 4) + 1] += sy * matrix[(c * 4) + 2];
    }

    return matrix;
}

void LevelScene::apply_terrain_occlusion(const GameScenery& game) {
    // Only the streamed chunk the game's records are is drawn (Going Commando: the level's own
    // terrain, or a chunk it loaded in its place).
    const int chunk =
        loaded_terrain_chunk(m_models, game.terrain_occlusion.size(), game.terrain_spheres);
    bool changed = chunk != m_terrain_chunk;

    m_terrain_chunk = chunk;

    // Give each primitive of that chunk its fragment's word from the game.
    for (Model& model : m_models) {
        // Every primitive of the model.
        for (Primitive& p : model.primitives) {
            // A primitive of the drawn chunk whose fragment the game lists takes its word.
            if (p.terrain_fragment >= 0 && p.terrain_chunk == chunk
                && static_cast<std::size_t>(p.terrain_fragment) < game.terrain_occlusion.size()) {
                const std::uint16_t word =
                    game.terrain_occlusion[static_cast<std::size_t>(p.terrain_fragment)];
                changed = changed || p.occlusion != word;
                p.occlusion = word;
            }
        }
    }

    // New words or a new far cull make the cached visible lists stale.
    if (changed || game.terrain_far != m_terrain_far) {
        m_terrain_far = game.terrain_far;

        // Each model's cached list is made again on its next use.
        for (auto& cached : m_pvs_models) {
            cached.valid = false;
        }
    }
}

void LevelScene::check_scenery_order(std::size_t k, const std::vector<std::array<float, 12>>& now) {
    const Scenery& scenery = m_scenery[k];
    MovedScenery& moved = m_moved[k];
    const std::size_t count = scenery.source.size();
    std::size_t same = 0;

    // Count the instances whose game translation is the loaded one (within 0.01).
    for (std::size_t i = 0; i < count; ++i) {
        const Mat4& m = scenery.source[i].matrix;

        same += std::abs(now[i][9] - m[12]) < 0.01f && std::abs(now[i][10] - m[13]) < 0.01f
                && std::abs(now[i][11] - m[14]) < 0.01f;
    }

    moved.checked = same * 10 >= count * 9 ? 1 : 0;

    // Fewer than nine in ten matching means the game's order is not the export's.
    if (moved.checked == 0) {
        log::warn(
            "{}: {} of {} game matrices are the loaded instances'; drawn as loaded",
            layer_name(kSceneryLayers[k]),
            same,
            count
        );
    }

    moved.state.assign(count, 0);
    moved.matrix.assign(count, renderer::identity());
    moved.lit.assign(count, renderer::identity());
    moved.lit_set.assign(count, 0xFF);
    moved.lit_points.assign(count, {});
}

std::uint8_t LevelScene::moved_state(
    const Mat4& m, const std::array<float, 12>& g, bool gone, Mat4& w
) {
    // How far a matrix entry may be from the loaded one and still be taken for it: the export
    // writes the game's floats, so only a move changes them.
    constexpr float kSame = 1.0e-3f;
    bool zero = true;
    bool same = true;

    // The game's matrix is three rows of four columns; the scene's is 4 by 4.
    for (std::size_t c = 0; c < 4; ++c) {
        // Zero unless a column other than the translation has a nonzero entry.
        for (std::size_t r = 0; r < 3; ++r) {
            const float v = g[(c * 3) + r];

            zero = zero && (c == 3 || v == 0.0f);
            same = same && std::abs(v - m[(c * 4) + r]) < kSame;
        }
    }

    // Zeroed or hidden by the game (2), as loaded (0), or else moved (1).
    if (zero || gone) {
        return 2;
    }

    // As loaded.
    if (same) {
        return 0;
    }

    // A moved instance takes the game's matrix, made 4 by 4: the three rows of each column, then
    // the fourth row of an affine matrix.
    for (std::size_t c = 0; c < 4; ++c) {
        // One entry of the column.
        for (std::size_t r = 0; r < 3; ++r) {
            w[(c * 4) + r] = g[(c * 3) + r];
        }

        w[(c * 4) + 3] = c == 3 ? 1.0f : 0.0f;
    }

    return 1;
}

bool LevelScene::move_layer(std::size_t k, const GameScenery& game) {
    const Scenery& scenery = m_scenery[k];
    MovedScenery& moved = m_moved[k];
    const auto& now = game.matrices[k];
    const std::size_t count = scenery.source.size();

    // A layer with no instances, or a game list of another length, is drawn as loaded.
    if (count == 0 || now.size() != count) {
        return false;
    }

    // The first time: the game's matrices must be the loaded instances', or the layer is
    // drawn as loaded (an edited level, another export's order).
    if (moved.checked < 0) {
        check_scenery_order(k, now);
    }

    // A layer whose matrices did not match the first time stays as loaded.
    if (moved.checked == 0) {
        return false;
    }

    const bool ties = kSceneryLayers[k] == Layer::Ties;
    // The ones the game hides by a bit of their record (GameScenery::tie_hidden): Dobbo
    // Orbit's buildings, whose ties stay where they stood once Giant Clank has knocked them
    // down, their collision mobys deleted.
    const auto& hidden = ties ? game.tie_hidden : game.shrub_hidden;
    bool changed = false;

    // Sort each instance: as loaded (0), moved (1), or zeroed or hidden by the game (2).
    for (std::size_t i = 0; i < count; ++i) {
        const Mat4& m = scenery.source[i].matrix;
        const bool gone = hidden.size() == count && hidden[i] != 0;
        const std::uint8_t state = moved_state(m, now[i], gone, moved.matrix[i]);

        m_moved_count += state == 1;
        changed = changed || state != moved.state[i];
        moved.state[i] = state;

        // Only an instance that is drawn and has relight data is lit again.
        if (state == 2) {
            continue;
        }

        const Mat4& where = state == 1 ? moved.matrix[i] : m;

        // A shrub with relight data, or a tie with it.
        if (!ties && i < m_shrub_relight.size()) {
            relight_scenery_shrub(k, i, state == 1, where, game);
        } else if (ties && i < m_tie_relight.size()) {
            relight_scenery_tie(k, i, state == 1, where, game);
        }
    }

    return changed;
}

void LevelScene::relight_scenery_shrub(
    std::size_t k, std::size_t i, bool moved_now, const Mat4& where, const GameScenery& game
) {
    const std::size_t count = m_scenery[k].source.size();
    MovedScenery& moved = m_moved[k];

    // A shrub a point light reaches (its record's list) or the game moved is lit again by
    // LightShrubs' pass with its merged third light; one neither, as loaded.
    const bool shrub_listed =
        game.shrub_lights.size() == count && game.shrub_spheres.size() == count;
    const std::uint16_t list = shrub_listed ? game.shrub_lights[i] : 0xFFFF;
    std::array<float, 32> key{};

    // Each nibble of the list names a point light (0xF ends it, four at most).
    for (std::uint16_t l = list, n = 0; (l & 0xF) != 0xF && n < 4; l >>= 4, ++n) {
        std::copy_n(
            m_point_lights.data() + (std::size_t{8} * (l & 7)), 8, key.data() + (std::size_t{8} * n)
        );
    }

    const std::uint8_t set = moved_now || list != 0xFFFF ? 0 : 0xFF;

    const std::array<float, 4> centre =
        shrub_listed ? game.shrub_spheres[i] : std::array<float, 4>{};
    key[31] = static_cast<float>(list);

    // The same set, matrix and lights as last time: its colours are already right.
    if (moved.lit_set[i] == set
        && (set == 0xFF || (moved.lit[i] == where && moved.lit_points[i] == key))) {
        return;
    }

    relight_shrub(i, set == 0xFF ? nullptr : &where, list, centre);
    moved.lit[i] = where;
    moved.lit_set[i] = set;
    moved.lit_points[i] = key;
}

void LevelScene::relight_scenery_tie(
    std::size_t k, std::size_t i, bool moved_now, const Mat4& where, const GameScenery& game
) {
    const std::size_t count = m_scenery[k].source.size();
    MovedScenery& moved = m_moved[k];
    const bool listed = game.tie_lights.size() == count && game.tie_spheres.size() == count;
    // A tie the game moved is lit again by where it is now, one a point light reaches with it
    // too; one neither moved nor reached, as loaded.
    std::array<TiePointLight, 4> points{};
    std::array<float, 32> key{};
    std::size_t lights = 0;

    // Each nibble of the list names a point light (0xF ends it, four at most).
    for (std::uint16_t list = listed ? game.tie_lights[i] : 0xFFFF; lights < 4; list >>= 4) {
        const std::size_t slot = list & 0xF;

        // 0xF ends the list.
        if (slot == 0xF) {
            break;
        }

        TiePointLight& p = points[lights];
        const float* bank = m_point_lights.data() + (8 * (slot & 7));

        p.colour = {bank[0], bank[1], bank[2]};
        p.falloff = bank[3];
        p.position = {bank[4], bank[5], bank[6]};
        p.reach = bank[7];
        std::copy_n(bank, 8, key.data() + (8 * lights));
        ++lights;
    }

    const std::uint8_t set = moved_now || lights > 0 ? m_tie_relight[i].light_set : 0xFF;

    // The same set, matrix and lights as last time: its colours are already right.
    if (moved.lit_set[i] == set
        && (set == 0xFF || (moved.lit[i] == where && moved.lit_points[i] == key))) {
        return;
    }

    // Neither moved nor reached: the colours as loaded.
    if (set == 0xFF) {
        relight_moved_tie(i, nullptr);
    } else {
        relight_moved_tie(
            i,
            &where,
            std::span<const TiePointLight>(points.data(), lights),
            listed ? game.tie_spheres[i] : std::array<float, 4>{}
        );
    }

    moved.lit[i] = where;
    moved.lit_set[i] = set;
    moved.lit_points[i] = key;
}

void LevelScene::relight_moved_tie(
    std::size_t i,
    const Mat4* matrix,
    std::span<const TiePointLight> points,
    const std::array<float, 4>& sphere
) {
    const Instance& instance = m_scenery[0].source[i];
    const TieRelight& relight = m_tie_relight[i];

    // No light texture, an unlit tie, or relight data out of range: nothing to relight.
    if (m_lights == 0 || instance.lights < 0 || relight.cls < 0
        || static_cast<std::size_t>(relight.cls) >= m_tie_relight_classes.size()
        || static_cast<std::size_t>(relight.first) + relight.count > m_tie_slots.size()) {
        return;
    }

    const TieRelightClass& cls = m_tie_relight_classes[static_cast<std::size_t>(relight.cls)];
    const std::size_t first = static_cast<std::size_t>(instance.lights);
    const std::size_t count = cls.vertices.size() / 5;

    // A class whose colours would run past the level's has nothing to send.
    if (first + count > m_light_colours.size()) {
        return;
    }

    std::vector<std::uint32_t> colours;

    // With a place and the game's light bank, light it as the game does; else the loaded colours.
    if (matrix != nullptr && m_light_sets.size() == std::size_t{16} * 16) {
        relight_tie(
            cls,
            std::span(m_tie_slots).subspan(relight.first, relight.count),
            *matrix,
            std::span<const float, 16>(
                m_light_sets.data() + (std::size_t{16} * relight.light_set), 16
            ),
            colours,
            points,
            sphere
        );
    } else {
        colours.assign(m_light_colours.begin() + first, m_light_colours.begin() + first + count);
    }

    upload_light_colours(first, colours);
}

void LevelScene::upload_light_colours(std::size_t first, std::span<const std::uint32_t> colours) {
    // Nothing to send, or a span past the texture's texels.
    if (colours.empty() || first + colours.size() > m_light_texels.size()) {
        return;
    }

    std::copy(
        colours.begin(), colours.end(), m_light_texels.begin() + static_cast<std::ptrdiff_t>(first)
    );
    m_light_dirty.emplace_back(first, first + colours.size());
}

void LevelScene::upload_light_rows(std::size_t from, std::size_t to) const {
    constexpr std::size_t kWidth = kLightWidth;
    const std::size_t first_row = from / kWidth;
    const std::size_t last_row = (to - 1) / kWidth;

    // A span within one row is sent as it is; one across rows sends its whole rows.
    if (first_row == last_row) {
        glTexSubImage2D(
            GL_TEXTURE_2D,
            0,
            static_cast<GLint>(from % kWidth),
            static_cast<GLint>(first_row),
            static_cast<GLsizei>(to - from),
            1,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            m_light_texels.data() + from
        );
        return;
    }

    glTexSubImage2D(
        GL_TEXTURE_2D,
        0,
        0,
        static_cast<GLint>(first_row),
        static_cast<GLsizei>(kWidth),
        static_cast<GLsizei>(last_row - first_row + 1),
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        m_light_texels.data() + (first_row * kWidth)
    );
}

void LevelScene::flush_light_colours() {
    // No colours changed since the last flush.
    if (m_light_dirty.empty()) {
        return;
    }

    // Spans less than a row apart are uploaded as one: the texels between them are sent again
    // as the texture already has them.
    constexpr std::size_t kWidth = kLightWidth;

    std::sort(m_light_dirty.begin(), m_light_dirty.end());
    glBindTexture(GL_TEXTURE_2D, m_lights);
    std::size_t from = m_light_dirty.front().first;
    std::size_t to = m_light_dirty.front().second;

    // Merge the sorted spans, sending a run when the next one starts more than a row away.
    for (const auto& [a, b] : m_light_dirty) {
        // Too far from the run: send the run and start a new one here.
        if (a > to + kWidth) {
            upload_light_rows(from, to);
            from = a;
        }

        to = std::max(to, b);
    }

    upload_light_rows(from, to);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_light_dirty.clear();
}

std::array<std::uint32_t, 24> LevelScene::game_shrub_colours(
    const LevelData::ShrubRelight& relight,
    const Mat4& matrix,
    std::uint16_t list,
    const std::array<float, 4>& centre
) const {
    // Ratchet & Clank's LightShrubs, which Going Commando's (0x2E2C38) is instruction for
    // instruction, point lights merged from the run-time record's centre and list.
    namespace geo = openrac::assets::rac1;
    geo::ShrubClass cls;

    cls.normals.assign(
        m_shrub_relight_classes[static_cast<std::size_t>(relight.cls)].begin(),
        m_shrub_relight_classes[static_cast<std::size_t>(relight.cls)].end()
    );
    geo::ShrubInstance inst;

    // The scene's matrix, column by column, into the game's shrub record.
    for (std::size_t c = 0; c < 4; ++c) {
        // One entry of the column.
        for (std::size_t r = 0; r < 4; ++r) {
            inst.matrix[c][r] = matrix[(c * 4) + r];
        }
    }

    inst.matrix[3][3] = 0.01f;
    inst.colour = relight.colour;
    inst.dir_lights = relight.select;
    geo::LightBank bank;

    // The game's 16 directional light sets.
    for (std::size_t s = 0; s < 16 && s < bank.sets.size(); ++s) {
        std::memcpy(&bank.sets[s], m_light_sets.data() + (16 * s), sizeof(geo::DirLightSet));
    }

    bank.count = 16;
    geo::PointLightBank points{};

    std::memcpy(points.data(), m_point_lights.data(), sizeof(points));
    const geo::ShrubPalette palette =
        geo::light_shrub_instance(cls, inst, bank, geo::ShrubPointLights{&points, list, &centre});
    std::array<std::uint32_t, 24> colours{};

    // Pack each colour as RGBA bytes, red lowest.
    for (std::size_t j = 0; j < 24; ++j) {
        colours[j] = static_cast<std::uint32_t>(palette[j][0])
                     | static_cast<std::uint32_t>(palette[j][1]) << 8
                     | static_cast<std::uint32_t>(palette[j][2]) << 16
                     | static_cast<std::uint32_t>(palette[j][3]) << 24;
    }

    return colours;
}

void LevelScene::relight_shrub(
    std::size_t i, const Mat4* matrix, std::uint16_t list, const std::array<float, 4>& centre
) {
    const Instance& instance = m_scenery[1].source[i];
    const LevelData::ShrubRelight& relight = m_shrub_relight[i];

    // No light texture, an unlit shrub, or relight data out of range: nothing to relight.
    if (m_lights == 0 || instance.lights < 0 || relight.cls < 0
        || static_cast<std::size_t>(relight.cls) >= m_shrub_relight_classes.size()) {
        return;
    }

    const std::size_t first = static_cast<std::size_t>(instance.lights);

    // A shrub's 24 colours would run past the level's.
    if (first + 24 > m_light_colours.size()) {
        return;
    }

    std::array<std::uint32_t, 24> colours{};

    // With a place and the game's light bank, light it as the game does; else the loaded colours.
    if (matrix != nullptr && m_light_sets.size() == std::size_t{16} * 16) {
        colours = game_shrub_colours(m_shrub_relight[i], *matrix, list, centre);
    } else {
        std::copy_n(
            m_light_colours.begin() + static_cast<std::ptrdiff_t>(first), 24, colours.begin()
        );
    }

    upload_light_colours(first, colours);
}

void LevelScene::add_moved_scenery(
    std::vector<Instance>& live,
    const std::array<bool, 2>& layers,
    const std::function<Mat4(std::size_t, std::size_t, const Mat4&)>& at
) const {
    // Each scenery layer the game ran this tick adds its moved instances.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        // A layer whose pass the game did not run this tick (the vendor's frozen world) has none.
        if (k >= layers.size() || !layers[k]) {
            continue;
        }

        const Scenery& scenery = m_scenery[k];
        const MovedScenery& moved = m_moved[k];

        // Each instance the game moved or the wind sways, and that is drawn.
        for (std::size_t i = 0; i < scenery.source.size(); ++i) {
            const std::uint8_t state = i < moved.state.size() ? moved.state[i] : 0;
            const bool sway = swaying(k, i);

            // Only moved (state 1) or swaying, drawn and not mod-hidden instances join the mobys.
            if ((state != 1 && !sway) || state == 2
                || (!scenery.drawn.empty() && scenery.drawn[i] == 0) || mod_hidden(k, i)) {
                continue;
            }

            Instance instance = scenery.source[i];
            const Mat4& now = state == 1 ? moved.matrix[i] : instance.matrix;

            // Between ticks the place is blended and the tick's lean put on it.
            instance.matrix = swayed(k, i, at ? at(k, i, now) : now);

            // Only a moved instance leaves its place in the visibility grid.
            if (state == 1) {
                instance.occlusion = Pvs::kAlways;
            }

            // A stable identity for the motion history: layer and place, apart from the mobys'
            // addresses (below 0x2000000).
            instance.temporal_id = (std::uint64_t{k + 1} << 40) | i;
            live.push_back(instance);
        }
    }
}

bool LevelScene::shrub_draws_usable() const {
    const Scenery& shrubs = m_scenery[1];

    return !shrubs.source.empty() && m_shrub_draws.size() == shrubs.source.size()
           && m_shrub_billboards.size() == shrubs.source.size();
}

void LevelScene::set_shrub_draws(std::vector<ShrubDraw> draws) {
    m_shrub_draws = std::move(draws);
}

void LevelScene::add_shrub_effects(std::vector<Instance>& live) const {
    // Without ShrubProc's choices for every shrub there are no fading shrubs or billboards.
    if (!shrub_draws_usable()) {
        return;
    }

    const auto& source = m_scenery[1].source;

    // Each shrub ShrubProc does not draw whole may add a fading mesh and a billboard.
    for (std::size_t i = 0; i < source.size(); ++i) {
        const ShrubDraw& draw = m_shrub_draws[i];

        // The fading list: the mesh at its vertex alpha, its texels at 0x0C and over writing depth.
        if (draw.mesh != 0 && draw.mesh < 0x80) {
            Instance mesh = source[i];

            mesh.matrix = swayed(1, i, mesh.matrix);
            mesh.tint[3] = static_cast<float>(draw.mesh) / 128.0f;
            mesh.blend = 4;
            live.push_back(mesh);
        }

        // The billboard: its first pass (0x80, TEST 0x5360b) as a moby's face, its second (TEST
        // 0x53001) blended without depth; coloured with the instance's average lit colour.
        if (draw.billboard != 0 && m_shrub_billboards[i] >= 0) {
            Instance billboard;

            billboard.model = static_cast<std::uint32_t>(m_shrub_billboards[i]);
            billboard.matrix = draw.billboard_matrix;
            billboard.tint = m_shrub_colours[i];
            billboard.tint[3] = static_cast<float>(draw.billboard) / 128.0f;
            billboard.blend = draw.billboard == 0x80 ? 1 : 5;
            billboard.occlusion = source[i].occlusion;
            live.push_back(billboard);
        }
    }
}

void LevelScene::remember_mobys(const std::vector<Instance>& instances) {
    auto& layout = m_moby_layout;
    const auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];

    layout.keys.resize(instances.size());
    layout.group.resize(instances.size());
    layout.slot.resize(instances.size());
    layout.spheres.resize(instances.size());
    layout.filled.assign(groups.size(), 0);
    layout.sphere_off = moby_sphere_culling_off();

    // Each instance's group, by its key (build_groups' lists are the groups, in order), and its
    // place in it, in the order build_groups appended it.
    for (std::size_t n = 0; n < instances.size(); ++n) {
        const std::uint32_t key = group_key(instances[n]);
        const std::size_t group = m_group_of_key.at(key);

        layout.keys[n] = key;
        layout.group[n] = static_cast<std::uint32_t>(group);
        layout.slot[n] = layout.filled[group]++;
        layout.spheres[n] = instances[n].world_sphere;
    }

    layout.valid = true;
}

void LevelScene::rewrite_moby(std::size_t n, const Instance& instance) {
    auto& layout = m_moby_layout;
    Group& g = m_groups[static_cast<std::size_t>(Layer::Mobys)][layout.group[n]];
    const std::uint32_t slot = layout.slot[n];
    const InstanceData data = instance_data(instance);
    const auto& sphere = instance.world_sphere;

    // NOLINTBEGIN(bugprone-suspicious-memory-comparison): the bits sent, on purpose
    const bool moved = std::memcmp(&g.cpu_instances[slot], &data, sizeof(data)) != 0
                       || std::memcmp(layout.spheres[n].data(), sphere.data(), sizeof(sphere)) != 0;
    // NOLINTEND(bugprone-suspicious-memory-comparison)
    g.cpu_instances[slot] = data;

    // Floating mobys keep their ids in step with their place.
    if (g.floats_on_water) {
        g.floating_ids[slot] = instance.temporal_id;
    }

    g.occlusion[slot] = instance.occlusion;

    // The same pose and sphere give the same bounds as before.
    if (moved) {
        g.caster_bounds[slot] =
            instance_bounds(m_models[g.model], data, sphere, layout.sphere_off, g.floats_on_water);
        layout.spheres[n] = sphere;
    }

    // The GPU's form also carries the PVS word, which may change with the same pose.
    if (gl::is_vulkan()) {
        g.gpu_bounds[slot] = gpu_cull_bounds(g.caster_bounds[slot], data, g.occlusion[slot]);
    }
}

bool LevelScene::rewrite_mobys(const std::vector<Instance>& instances) {
    auto& layout = m_moby_layout;
    auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];

    // No layout, one of another count of mobys, or bounds made with the sphere switch otherwise
    // (OPENRAC_MOBY_SPHERE_CULL_OFF changed since): they are grouped again.
    if (!layout.valid || instances.size() != layout.keys.size()
        || layout.filled.size() != groups.size()
        || layout.sphere_off != moby_sphere_culling_off()) {
        return false;
    }

    // A moby of another class, blend or shadow role at a place: the membership changed.
    for (std::size_t n = 0; n < instances.size(); ++n) {
        // Another key at this place: grouped again.
        if (group_key(instances[n]) != layout.keys[n]) {
            return false;
        }
    }

    // Each moby's attributes into its place; its bounds again only when its pose or sphere moved.
    for (std::size_t n = 0; n < instances.size(); ++n) {
        rewrite_moby(n, instances[n]);
    }

    // Each group's instances sent, and what build_groups derives from them made again.
    for (Group& g : groups) {
        fill_group(g, g.cpu_instances, GL_STREAM_DRAW);
        g.shadow_solid_instances = solid_shadow_instances(g.cpu_instances);
        merge_group_box(
            g, std::none_of(g.cpu_instances.begin(), g.cpu_instances.end(), [](const auto& data) {
                return data.moby_light[3] > 1.5f;
            })
        );
        g.camera_valid = false;
        g.pvs_valid = false;
    }

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    return true;
}

void LevelScene::set_moby_instances(
    const std::vector<Instance>& instances, const std::vector<JointColumns>& matrices
) {
    upload_palette(matrices);
    set_instances(Layer::Mobys, instances);
}

void LevelScene::set_palette(const std::vector<JointColumns>& matrices) {
    if (upload_palette(matrices) && !m_folded_moby_source.empty()) {
        // A caller may change the palette without replacing the instances. Reevaluate folded
        // transforms before any pass can see the new skin with the old world matrix.
        m_camera_visibility[static_cast<std::size_t>(Layer::Mobys)].recording = 0;
        if (!renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
            || !rewrite_mobys(m_folded_moby_source)) {
            regroup_layer(Layer::Mobys, m_folded_moby_source);
        }
    }
}

bool LevelScene::upload_palette(const std::vector<JointColumns>& matrices) {
    // The CPU time of the joint palette's upload, every frame the mobys move.
    const stats::Scope pass("moby palette");

    // No joints this frame: the texture keeps the last palette.
    if (matrices.empty()) {
        return false;
    }

    // The texture is made on first use, read texel for texel with no filtering.
    if (m_palette == 0) {
        glGenTextures(1, &m_palette);
        glBindTexture(GL_TEXTURE_2D, m_palette);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    }

    // Whole rows: the matrices, then zeros to the end of the last row.
    constexpr std::size_t kPerRow = kPaletteWidth / 4;
    const std::size_t rows = (matrices.size() + kPerRow - 1) / kPerRow;

    stats::gauge("moby palette rows", double(rows));

    // The texture holds these joints already, bit for bit (a still palette): nothing is sent.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
        && rows <= m_palette_rows && same_palette(matrices, m_palette_data, rows * kPerRow)) {
        stats::gauge("moby palette changed rows", 0);
        stats::gauge("moby palette uploaded rows", 0);
        stats::gauge("moby palette upload calls", 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        return false;
    }

    // On Vulkan, with the same row count, only the rows that changed are sent.
    if (gl::is_vulkan() && renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
        && rows <= m_palette_rows && m_palette_data.size() == rows * kPerRow) {
        send_changed_palette_rows(copy_changed_rows(matrices, m_palette_data, rows), rows);
        return true;
    }

    send_whole_palette(matrices, rows);
    return true;
}

LevelScene::PaletteRuns LevelScene::copy_changed_rows(
    const std::vector<JointColumns>& matrices, std::vector<JointColumns>& held, std::size_t rows
) {
    constexpr std::size_t kPerRow = kPaletteWidth / 4;
    std::array<JointColumns, kPerRow> last{};
    const auto tail = matrices.size() - ((rows - 1) * kPerRow);

    std::copy_n(matrices.data() + ((rows - 1) * kPerRow), tail, last.data());
    PaletteRuns found;

    // Compare each row with what the texture holds; the last row is padded with zeros.
    for (std::size_t row = 0; row < rows; ++row) {
        const auto* source = row + 1 == rows ? last.data() : matrices.data() + (row * kPerRow);
        auto* previous = held.data() + (row * kPerRow);

        // An unchanged row is not sent.
        // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): the bits sent, on purpose
        if (std::memcmp(source, previous, sizeof(last)) == 0) {
            continue;
        }

        std::copy_n(source, kPerRow, previous);
        ++found.changed_rows;
        found.add(row);
    }

    return found;
}

void LevelScene::PaletteRuns::add(std::size_t row) {
    // Up to eight runs of changed rows are kept; past that, the count says there were more.
    if (count > runs.size()) {
        return;
    }

    // A row right after the last run extends it.
    if (count != 0 && runs[count - 1].second == row) {
        runs[count - 1].second = row + 1;
    } else if (count < runs.size()) {
        // A new run, while there is room for one.
        runs[count++] = {row, row + 1};
    } else {
        // No room: count it, so the upload falls back to whole rows.
        ++count;
    }
}

void LevelScene::send_changed_palette_rows(const PaletteRuns& found, std::size_t rows) const {
    constexpr std::size_t kPerRow = kPaletteWidth / 4;

    static const bool& full_upload =
        stats::probe("OPENRAC_VK_PALETTE_PARTIAL_OFF", "Upload complete Vulkan joint palettes");

    stats::gauge("moby palette changed rows", double(found.changed_rows));
    // Limit transfer calls when dirty rows are scattered or cover most of the palette.
    const bool sparse =
        !full_upload && found.count <= found.runs.size() && found.changed_rows <= rows / 2;

    glBindTexture(GL_TEXTURE_2D, m_palette);
    const auto upload_rows = [&](std::size_t first, std::size_t end) {
        glTexSubImage2D(
            GL_TEXTURE_2D,
            0,
            0,
            static_cast<GLint>(first),
            kPaletteWidth,
            static_cast<GLsizei>(end - first),
            GL_RGBA,
            GL_FLOAT,
            m_palette_data.data() + (first * kPerRow)
        );
    };

    // Few runs of few rows: send each run; else send every row in one call.
    if (sparse) {
        // One upload call per run.
        for (const auto& [first, end] : std::span(found.runs).first(found.count)) {
            upload_rows(first, end);
        }
    } else {
        upload_rows(0, rows);
    }

    stats::gauge("moby palette uploaded rows", double(sparse ? found.changed_rows : rows));
    stats::gauge("moby palette upload calls", double(sparse ? found.count : 1));
    glBindTexture(GL_TEXTURE_2D, 0);
}

void LevelScene::send_whole_palette(const std::vector<JointColumns>& matrices, std::size_t rows) {
    constexpr std::size_t kPerRow = kPaletteWidth / 4;

    stats::gauge("moby palette changed rows", double(rows));
    stats::gauge("moby palette uploaded rows", double(rows));
    stats::gauge("moby palette upload calls", 1);
    m_palette_data.assign(rows * kPerRow, JointColumns{});
    std::copy(matrices.begin(), matrices.end(), m_palette_data.begin());
    glBindTexture(GL_TEXTURE_2D, m_palette);

    // The texture keeps its storage while the palettes fit in it: only its texels are sent.
    if (rows > m_palette_rows) {
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            static_cast<GLint>(kRgba32f),
            kPaletteWidth,
            static_cast<GLsizei>(rows),
            0,
            GL_RGBA,
            GL_FLOAT,
            m_palette_data.data()
        );
        m_palette_rows = rows;
    } else {
        glTexSubImage2D(
            GL_TEXTURE_2D,
            0,
            0,
            0,
            kPaletteWidth,
            static_cast<GLsizei>(rows),
            GL_RGBA,
            GL_FLOAT,
            m_palette_data.data()
        );
    }

    glBindTexture(GL_TEXTURE_2D, 0);
}
}  // namespace openrac::scene
