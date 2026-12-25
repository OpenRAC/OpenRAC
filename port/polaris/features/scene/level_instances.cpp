// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LevelScene's instances, part of level_renderer.h: grouping a layer's instances by model into
// instanced draws with their culling bounds. The scenery the game moves, hides or relights is in
// level_scenery.cpp, the mobys' joint palette in level_palette.cpp.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

#include "common/float_encoding.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/vertex_inputs.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace openrac::scene {

using namespace render_detail;

void LevelScene::make_inputs(
    renderer::gpu::VertexInputs& inputs, const MeshBuffers& buffers, unsigned instances
) const {
    using renderer::gpu::VertexField;
    using renderer::gpu::VertexFormat;

    static constexpr std::array kSurface{
        VertexField{0, VertexFormat::Float3, offsetof(SurfaceVertex, position)},
        VertexField{1, VertexFormat::Float3, offsetof(SurfaceVertex, normal)},
        VertexField{2, VertexFormat::Float2, offsetof(SurfaceVertex, uv)},
        VertexField{3, VertexFormat::Float4, offsetof(SurfaceVertex, colour)},
        VertexField{12, VertexFormat::Float1, offsetof(SurfaceVertex, light_slot)},
    };
    static constexpr std::array kSkin{
        VertexField{10, VertexFormat::Byte4, 0},
        VertexField{11, VertexFormat::Float4, offsetof(SkinVertex, weights)},
    };
    // The matrix takes an input a column.
    static constexpr std::array kInstance{
        VertexField{4, VertexFormat::Float4, 0},
        VertexField{5, VertexFormat::Float4, 4 * sizeof(float)},
        VertexField{6, VertexFormat::Float4, 8 * sizeof(float)},
        VertexField{7, VertexFormat::Float4, 12 * sizeof(float)},
        VertexField{8, VertexFormat::Half4, offsetof(InstanceData, tint)},
        VertexField{9, VertexFormat::Float1, offsetof(InstanceData, palette)},
        VertexField{13, VertexFormat::Float1, offsetof(InstanceData, lights)},
        VertexField{14, VertexFormat::Float4, offsetof(InstanceData, moby_light)},
        VertexField{15, VertexFormat::Float4, offsetof(InstanceData, moby_ambient)},
    };
    static constexpr std::array kPosition{VertexField{0, VertexFormat::Float3, 0}};

    // The weights lie after the vertices.
    const std::size_t skin = buffers.vertex_count * sizeof(SurfaceVertex);

    const std::array<renderer::gpu::VertexStream, 4> streams{{
        {.buffer = buffers.vertices, .layout = {kSurface, sizeof(SurfaceVertex)}},
        {.buffer = buffers.vertices, .layout = {kSkin, sizeof(SkinVertex)}, .start = skin},
        {.buffer = instances, .layout = {kInstance, sizeof(InstanceData)}, .per_instance = true},
        {.buffer = buffers.positions, .layout = {kPosition, 3 * sizeof(float)}},
    }};

    // The last stream only with vertex-position-stream.
    inputs.make(std::span(streams).first(m_position_stream ? 4 : 3), buffers.indices);
}

// Follows vertex-position-stream when it is switched while a level is loaded (the Graphics sweep,
// the equivalence test): the inputs of every group made so far are made again.
void LevelScene::sync_position_stream() {
    const bool wanted =
        m_positions.id() != 0
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VertexPositionStream);

    // Nothing to do while the option matches what the groups already read.
    if (wanted == m_position_stream) {
        return;
    }

    m_position_stream = wanted;
    const auto remake = [this](
                            renderer::gpu::VertexInputs& inputs,
                            std::uint32_t model,
                            const renderer::gpu::Buffer& instances
                        ) {
        // A group not made yet (an empty compact list, say) has none.
        if (inputs.id() != 0) {
            make_inputs(inputs, buffers_of(model), instances.id());
        }
    };

    // Every group made so far: the drawn ones and the idle ones kept for reuse.
    for (auto* all : {&m_groups, &m_idle}) {
        // One list of groups per layer.
        for (auto& groups : *all) {
            // A group has up to three: its own and its PVS and camera survivors'.
            for (DrawGroup& g : groups) {
                remake(g.inputs, g.model, g.instances);
                remake(g.camera_inputs, g.model, g.camera_instances);
                remake(g.pvs_inputs, g.model, g.pvs_instances);
            }
        }
    }

    remake(m_shadow_compact.inputs, m_shadow_compact.model, m_shadow_compact.instances);

    // Each chunk's compact shadow group too.
    for (DrawGroup& compact : m_chunk_shadow_compact) {
        remake(compact.inputs, compact.model, compact.instances);
    }
}

// The buffers a model's groups read: those of its chunk when add_loaded_models added it,
// else the level's.
MeshBuffers LevelScene::buffers_of(std::uint32_t model) const {
    // A model added in a chunk reads that chunk's buffers (chunk numbers count from 1).
    if (model < m_model_chunk.size() && m_model_chunk[model] != 0) {
        const ChunkBuffers& chunk = m_chunks[m_model_chunk[model] - 1];

        return {
            chunk.vertices.id(),
            chunk.positions.id(),
            chunk.indices.id(),
            chunk.first_vertex,
            chunk.vertex_count,
            chunk.index_count
        };
    }

    return {
        m_vertices.id(), m_positions.id(), m_indices.id(), 0, m_vertex_count, m_index_buffer_words
    };
}

// The compact group shadow casting fills with a group's surviving instances, one for the level's
// buffers and one for each chunk's (a group reads one set of buffers).
DrawGroup& LevelScene::shadow_compact_of(std::uint32_t model) {
    // A model added in a chunk shares its chunk's compact group.
    if (model < m_model_chunk.size() && m_model_chunk[model] != 0) {
        m_chunk_shadow_compact.resize(m_chunks.size());
        return m_chunk_shadow_compact[m_model_chunk[model] - 1];
    }

    return m_shadow_compact;
}

// A group of a class model's instances, with an instance buffer of its own (empty until
// fill_group).
DrawGroup LevelScene::make_group(std::uint32_t model) {
    DrawGroup g;

    g.model = model;
    g.instances.write({}, renderer::gpu::Usage::Static);
    make_inputs(g.inputs, buffers_of(model), g.instances.id());

    return g;
}

// A group's instances, sent to its buffer. `usage`: Static for the level's own, sent once;
// Stream for the live ones, sent again every frame (the driver then gives the buffer new
// storage rather than wait for the frame still drawing from the old one).
void LevelScene::fill_group(
    DrawGroup& g, const std::vector<InstanceData>& list, renderer::gpu::Usage usage
) {
    g.count = static_cast<int>(list.size());
    g.no_script_emission = std::all_of(list.begin(), list.end(), [](const InstanceData& instance) {
        return instance.moby_light[3] >= -0.5f;
    });

    if (g.blend != 0 && !list.empty()) {
        std::uint16_t low = 0x7C00u;
        std::uint16_t high = 0;

        for (const auto& instance : list) {
            const auto alpha = instance.tint[3];

            // Negative and non-finite half-floats have no useful conservative bound.
            if (alpha >= 0x7C00u) {
                high = 0x7C00u;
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
        g.tint_alpha = high >= 0x7C00u ? std::array{0.f, std::numeric_limits<float>::infinity()}
                                       : std::array{decode(low), decode(high)};
    }

    g.instances.write(renderer::gpu::bytes_of(list), usage);
}

// Returns whether every instance of `instances` is opaque and lit as scenery, so that the opaque
// shadow shader (no texture, no discard) may draw the group's opaque faces.
bool LevelScene::solid_shadow_instances(const std::vector<InstanceData>& instances) {
    return std::all_of(instances.begin(), instances.end(), [](const InstanceData& data) {
        // Positive finite half-floats compare in their encoded order.
        return data.tint[3] >= 0x3C00u && data.tint[3] < 0x7C00u && data.moby_light[3] <= 0.5f;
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
InstanceData LevelScene::instance_data(const Instance& instance) const {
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
CasterBounds LevelScene::instance_bounds(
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

DrawGroup LevelScene::take_group(Layer layer, std::uint32_t model) {
    auto& idle = m_idle[static_cast<std::size_t>(layer)];

    // A live layer draws the same classes frame after frame: each keeps its vertex array and
    // buffer, and only the instances are sent again.
    auto kept = std::find_if(idle.begin(), idle.end(), [&](const DrawGroup& g) {
        return g.model == model;
    });

    // No idle group of this model: a new one.
    if (kept == idle.end()) {
        return make_group(model);
    }

    DrawGroup g = std::move(*kept);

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
        DrawGroup g = take_group(layer, list.key >> 6);

        g.blend = static_cast<int>((list.key >> 1) & 7);
        g.hero_shadow_caster = (list.key & 1) != 0;
        g.gameplay_essential = (list.key & 16) != 0;
        g.floats_on_water = (list.key & 32) != 0;
        fill_group(
            g, list.instances, live ? renderer::gpu::Usage::Stream : renderer::gpu::Usage::Static
        );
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

        // A static group's instances change only when the layer is set again: registered then, a
        // view's GPU batch of them sends only the view (gpu-resident-instances, RENDER_PERF.md).
        if (!live
            && renderer::render_opt::enabled(renderer::render_opt::Opt::GpuResidentInstances)) {
            vk::gpu_register_instances(g.instances.id(), g.gpu_bounds);
        }

        groups.push_back(std::move(g));
    }
}

void LevelScene::set_caster_bounds(
    DrawGroup& g, const std::vector<std::array<float, 4>>& spheres, bool sphere_off
) const {
    g.caster_bounds.clear();
    g.gpu_bounds.clear();
    g.caster_bounds.reserve(g.cpu_instances.size());
    g.gpu_bounds.reserve(g.cpu_instances.size());

    // Rigid meshes keep their tighter native boxes. Animated meshes use the
    // game's current world sphere, never their bind-pose box. Missing or
    // malformed spheres remain unbounded. Refresh on every instance upload.
    for (std::size_t n = 0; n < g.cpu_instances.size(); ++n) {
        const CasterBounds bounds = instance_bounds(
            m_models[g.model], g.cpu_instances[n], spheres[n], sphere_off, g.floats_on_water
        );
        g.caster_bounds.push_back(bounds);

        // The GPU culler's copy of the same box.
        g.gpu_bounds.push_back(gpu_cull_bounds(bounds, g.cpu_instances[n], g.occlusion[n]));
    }
}

void LevelScene::set_shadow_geometry_bounds(DrawGroup& g, Layer layer) const {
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

void LevelScene::merge_group_box(DrawGroup& g, bool may_bound) {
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
    const DrawGroup& group, const renderer::GpuCullView& view
) {
    static_assert(sizeof(InstanceData) == 112);
    return vk::gpu_instances(group.instances.id(), group.gpu_bounds, view);
}

void LevelScene::submit_instances(
    renderer::GpuInstanceBatch batch, unsigned first, unsigned count, int instances, int short_base
) {
    // The settings sweep's experiment: the draw is kept, its triangles are not.
    if (m_sweep_one_triangle) {
        count = std::min(count, 3u);
    }

    // A GPU-culled batch draws through the Vulkan backend's indirect stream.
    if (batch) {
        // A batch from an older frame can no longer be drawn; that is a hard error.
        if (!vk::draw_gpu_instances(
                batch, first, count, short_base >= 0, std::max(short_base, 0)
            )) {
            throw std::runtime_error("GPU instance batch expired before draw submission");
        }

        return;
    }

    // A model with indices of its own draws them as 16-bit ones.
    if (short_base >= 0) {
        // The call only fails without a frame to record into.
        if (!vk::draw_short_indexed_instances(first, count, instances, short_base)) {
            throw std::runtime_error("16-bit instance draw could not be recorded");
        }

        return;
    }

    renderer::gpu::draw_indices(
        first, count, renderer::gpu::IndexType::Bits32, static_cast<unsigned>(instances)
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

}  // namespace openrac::scene
