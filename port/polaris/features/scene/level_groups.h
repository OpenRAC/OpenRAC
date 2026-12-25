// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The instances of a level on the GPU: how they are grouped, culled and stored (LevelScene).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "polaris/core/gpu_draw.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/level.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::scene {

// An instance's box in the world, for culling it against a camera or a shadow cascade.
struct CasterBounds {
    renderer::Vec3 low{}, high{};  // The box's corners.
    bool valid = false;            // False: no box, so never culled.
};

// One instance, as the vertex shader's per-instance attributes take it.
struct InstanceData {
    float matrix[16];       // Class-to-world, column-major.
    std::uint16_t tint[4];  // Half-float Instance::tint, fetched as floating-point attributes.
    float palette;          // Instance::palette.
    float lights;           // Instance::lights.
    float moby_light[4];    // Instance::moby_light; w above 1.5 marks a UI instance.
    float moby_ambient[4];  // Instance::moby_ambient.
};

// The instances of one model in one layer that share their state, drawn with one instanced
// call per material, and the lists culling keeps of them.
struct DrawGroup {
    // Instance flags all its instances share (their grouping key).
    bool hero_shadow_caster = false;
    bool gameplay_essential = false;
    bool floats_on_water = false;
    bool no_script_emission = false;
    bool shadow_solid_instances = false;        // tint/glow cannot discard opaque static faces
    std::uint32_t model = 0;                    // The scene model drawn.
    int blend = 0;                              // Instance::blend of all its instances
    std::array<float, 2> tint_alpha{0.f, 0.f};  // Conservative range of effect instance alphas.
    renderer::gpu::VertexInputs inputs;         // The model's mesh with this group's instances.
    renderer::gpu::Buffer instances;            // instance buffer
    int count = 0;                              // The instances in it.
    // A static group's instances' box in the world, for leaving it out when the camera does
    // not see it (draw_layer); bounded false: always drawn (live mobys).
    bool bounded = false;
    renderer::Vec3 low{}, high{};
    // A copy of its instances, for culling and packing on the CPU.
    std::vector<InstanceData> cpu_instances;
    std::vector<std::uint64_t> floating_ids;  // CPU only, independent of GPU instance layout.
    // Each instance's box in the world, as cpu_instances.
    std::vector<CasterBounds> caster_bounds;
    // The same boxes as the GPU culler takes them.
    std::vector<renderer::GpuCullBounds> gpu_bounds;
    // The GPU culler's lists: against the camera, and against the PVS alone (no planes).
    renderer::GpuInstanceBatch gpu_camera, gpu_pvs;
    // A lone static instance's box per shadow geometry chunk, for culling chunks by cascade.
    std::vector<CasterBounds> shadow_geometry_bounds;
    // Each instance's occlusion word, tested against the PVS mask.
    std::vector<std::uint16_t> occlusion;
    // The instances the PVS leaves, in a compact buffer when some are left out; valid for
    // `pvs_mask`.
    renderer::gpu::VertexInputs pvs_inputs;
    renderer::gpu::Buffer pvs_instances;
    int pvs_count = 0;
    bool pvs_valid = false;
    Pvs::Mask pvs_mask{};
    // The instances the PVS and the camera both leave; valid for `camera_clip`.
    renderer::gpu::VertexInputs camera_inputs;
    renderer::gpu::Buffer camera_instances;
    int camera_count = 0;
    bool camera_valid = false;
    renderer::Mat4 camera_clip{};
};

// build_groups' lists, by model, kept for their storage.
struct InstanceGroup {
    std::uint32_t key = 0;                      // The group_key its instances share.
    std::vector<InstanceData> instances;        // The instances, in the order they came.
    std::vector<std::uint64_t> floating_ids;    // Floating instances' temporal ids.
    std::vector<std::array<float, 4>> spheres;  // CPU only: no extra GPU instance attributes
    std::vector<std::uint16_t> occlusion;       // Each instance's occlusion word.
};

// Where set_instances' last regrouping put each moby (rewrite_mobys): its key, its group of
// m_groups[Mobys] and its place there, the sphere its bounds came from, and each group's count.
struct MobyLayout {
    std::vector<std::uint32_t> keys;            // Per moby, its group_key.
    std::vector<std::uint32_t> group;           // Per moby, its group.
    std::vector<std::uint32_t> slot;            // Per moby, its place in the group.
    std::vector<std::array<float, 4>> spheres;  // Per moby, the sphere of its bounds.
    std::vector<std::uint32_t> filled;          // Per group, its instance count.
    bool sphere_off = false;  // OPENRAC_MOBY_SPHERE_CULL_OFF when the groups were made.
    bool valid = false;       // False until a regrouping, and after an upload or release.
};

// Surface and skin attributes share an allocation but occupy separate streams. Rigid
// scenery reads a tighter stride without unused weights/joints between vertices.
struct SurfaceVertex {
    float position[3], normal[3], uv[2], colour[4], light_slot;
};

struct SkinVertex {
    std::uint8_t joints[4];
    float weights[4];
};

static_assert(sizeof(SurfaceVertex) + sizeof(SkinVertex) == sizeof(Vertex));
static_assert(offsetof(Vertex, joints) == offsetof(SurfaceVertex, light_slot));
static_assert(offsetof(Vertex, light_slot) - offsetof(Vertex, joints) == sizeof(SkinVertex));

// The three buffers a model's vertex arrays read: the level's (upload), or those of the chunk
// the model was added in (add_loaded_models).
struct MeshBuffers {
    unsigned vertices = 0;         // The wide vertices.
    unsigned positions = 0;        // the vertices' positions alone (vertex-position-stream)
    unsigned indices = 0;          // The indices.
    std::size_t first_vertex = 0;  // The buffers' first vertex in the level's numbering.
    std::size_t vertex_count = 0;  // The vertices in them.
    std::size_t index_count = 0;   // The indices in them.
};

// The buffers of a chunk of models loaded after the level.
struct ChunkBuffers {
    renderer::gpu::Buffer vertices;   // As MeshBuffers has them.
    renderer::gpu::Buffer positions;  // The same.
    renderer::gpu::Buffer indices;    // The same.
    std::size_t first_vertex = 0;     // The buffers' first vertex in the level's numbering.
    std::size_t vertex_count = 0;     // The vertices in them.
    std::size_t index_count = 0;      // The indices in them.
};

// The compact vertex inputs and instance buffer of a group, made on first use.
struct CompactBuffers {
    renderer::gpu::VertexInputs& inputs;  // Empty before they are made.
    renderer::gpu::Buffer& instances;     // The instance buffer.
};

// The steps of add_loaded_models.
// The chunk the models loaded since the upload go into: their indices in its own numbering,
// its first vertex in the level, and its number (0 without buffers).
struct LoadedChunk {
    const std::vector<std::uint32_t>& indices;
    std::size_t first_vertex;
    std::uint32_t number;
};

// The sizes of the level as the scene has it (upload, add_loaded_models): what is added next
// starts there.
struct LevelSizes {
    std::size_t models = 0, vertices = 0, indices = 0, materials = 0, images = 0;
};

// The changed rows of a palette upload, in up to eight runs of neighbours.
struct PaletteRuns {
    std::array<std::pair<std::size_t, std::size_t>, 8> runs{};  // Each run's first row and end.
    std::size_t count = 0;         // The runs, past eight when there were more.
    std::size_t changed_rows = 0;  // The rows that changed.

    // Adds changed `row` to the last run when it follows it, else as a new run.
    void add(std::size_t row);
};

// One consecutive run of compatible motion instances, preserving draw order.
struct MotionBatch {
    std::uint32_t model = 0;       // Shared geometry and material runs.
    unsigned group = 0;            // Current moby geometry VAO.
    int first = 0;                 // First nine-texel pose record.
    int count = 0;                 // Instances submitted together.
    bool floats_on_water = false;  // Shared deformation selection for this batch.
};

struct MotionRange {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    renderer::TextureHandle texture = 0;
    float alpha = 1.f;
    int layers = 0;
};

}  // namespace openrac::scene
