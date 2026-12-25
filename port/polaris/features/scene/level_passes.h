// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What LevelScene prepares to draw a layer in colour: its culling, its passes and its materials.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/gpu_draw.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_groups.h"
#include "polaris/gpu/buffer.h"

namespace openrac::scene {

// One layer's culling counts against the camera this frame, for stats.
struct CameraCulling {
    std::uint64_t candidates = 0, rejected = 0, submitted = 0, unbounded = 0;
};

// The view inputs whose GPU batches can be reused within one recording.
struct CameraVisibility {
    renderer::Mat4 clip{};        // The camera's clip matrix.
    Pvs::Mask mask{};             // The PVS mask.
    std::uint64_t recording = 0;  // The GPU recording they were made in; 0 none.
    bool culling_off = false;     // Whether camera culling was off.
};

// A terrain model's primitives the PVS mask leaves, their indices packed in a buffer of their
// own when some were left out; made again only when the mask changes.
struct PvsModel {
    Pvs::Mask mask{};                   // The mask it was made for.
    bool valid = false;                 // False until made, or after the words change.
    bool filter = false;                // Whether PVS and terrain visibility were applied.
    renderer::gpu::Buffer indices;      // The packed index buffer, made when it is needed.
    std::size_t index_bytes = 0;        // Its size; 0 when the original stream suffices.
    std::size_t rejected = 0;           // The primitives left out.
    std::vector<Primitive> primitives;  // The kept ones, at their packed offsets.
};

// A see-through model's indices with their winding repaired (prepare_transparent_winding),
// drawn in place of its own.
struct RepairedWinding {
    renderer::gpu::Buffer buffer;   // The repaired indices, if any were made.
    std::uint32_t first_index = 0;  // The first rendered index they stand in for.
    std::size_t bytes = 0;          // The buffer's size.
    bool checked = false;           // True once the model was looked at.
};

// The steps of draw_layer.
// How a layer is culled against the camera this pass.
struct LayerCulling {
    Layer layer = Layer::Sky;                      // The layer culled.
    renderer::Mat4 view_projection{};              // The culling camera's or inspection clip.
    std::array<std::array<float, 4>, 4> sides{};   // Its four side planes.
    std::array<std::array<float, 4>, 6> planes{};  // Its six planes.
    bool inspection = false;                       // Whether an inspection view culls it.
    bool camera_culling_off = false;               // Whether the camera test is off.
    bool pvs_off = false;                          // Whether the PVS profiling switch is on.
    bool use_pvs = false;                          // Whether the PVS mask is applied.
    Pvs::Mask pvs_mask{};                          // The PVS mask.
    bool gpu = false;                              // Whether the GPU culls the instances.
    bool cache_visibility = false;                 // Whether the GPU batches may be reused.
    std::uint64_t recording = 0;                   // The GPU recording; 0 none.
    bool reuse_camera = false;                     // Whether the last visibility is reused.
    renderer::GpuCullView gpu_view;                // The culling the GPU path draws with.
    std::uint64_t pvs_rejected = 0;                // Instances the PVS culled on the CPU path.
};

// A layer's draw as draw_layer was asked for it.
struct LayerDrawPass {
    Layer layer;                        // The layer drawn.
    const renderer::FrameInput& input;  // The frame.
    renderer::RenderState& state;       // The frame's render state.
    std::string_view pass_name;         // Its own pass's name; empty for the layer's.
    bool world_view;                    // Whether the world view draws it.
    bool colour_batch;                  // Whether the opaque colour is batched.
    bool own_colour_pass;               // Whether it draws in a colour pass of its own.
};

// A layer's colour round as draw_layer culled it: what prepare_layer_colour and
// draw_visible_layer read.
struct LayerColourDraw {
    Layer layer;                        // The layer drawn.
    const renderer::FrameInput& input;  // The frame.
    renderer::RenderState& state;       // The frame's render state.
    const renderer::GpuCullView& view;  // The camera's culling, for the GPU path.
    bool inspection;                    // Whether an inspection view draws it.
    bool colour_batch;                  // Whether the opaque colour is batched.
    bool pvs_enabled;                   // Whether the level has PVS data in use.
    std::uint64_t pvs_rejected;         // Instances the PVS culled, for stats.
    bool world_view;                    // Whether the world view draws it.
};

// A model's distinct materials for the classic pass, and whether any is cutout or metal.
struct ClassicMaterials {
    std::vector<int> slots;  // Its material indices, each once.
    bool cutout = false;     // True when one of them is cutout.
    bool metal = false;      // True when one of them is metal.
};

// The steps of the scene's upload, release and colour functions.
// A layer's colour pass as classic_colour_inputs gathers what it reads.
struct ClassicInputsPass {
    Layer layer;                         // The layer drawn.
    const renderer::RenderState& state;  // The frame's state; its depth_prepass flag.
    const renderer::GpuCullView& view;   // The camera's culling.
    bool inspection;                     // Whether an inspection view draws it.
    bool authored;                       // Whether enhanced materials draw it.
};

// One material of a group as the colour round draws it, its images already prepared.
struct PreparedMaterialDraw {
    int slot;                                               // Its index in the materials.
    const Material* material;                               // As the lighting hook resolves it.
    std::uint64_t variant;                                  // The hook's material variant.
    renderer::TexturePool::PreparedTextureColours colours;  // Its colour image.
    unsigned emission;                                      // Its emission image; 0 none.
    bool glass;                                             // Drawn as authored glass.
};

// What a layer's colour round reads and draws, gathered before it records.
struct PreparedLayerColour {
    renderer::RasterInputs inputs;          // The main colour passes' inputs.
    renderer::RasterInputs effect_inputs;   // The mobys' effect passes' inputs.
    renderer::RasterInputs overlay_inputs;  // The mobys' glass and metal overlay's inputs.
    unsigned passes = 0;                    // The passes any group draws, as a bit set.
    std::uint64_t rejected_primitives = 0;  // Primitives left out, for stats.
};

// A group's run in m_prepared_materials and the passes it draws.
struct PreparedDrawGroup {
    std::size_t first_material;  // Its first entry in m_prepared_materials.
    unsigned passes = 0;         // The passes its materials draw, as a bit set.
};

// The steps of prepare_layer_colour.
// The masks of a moby layer's colour round: which steps each kind of group draws, one bit per
// step.
struct MobyPassMasks {
    unsigned passes = 0;          // Ordinary moby groups' steps.
    unsigned opaque_glow = 0;     // Glow steps with an opacity split, in the opaque pass.
    unsigned glow_only = 0;       // Steps that draw only the glow.
    unsigned translucent = 0;     // The translucent step.
    unsigned overlay = 0;         // The metal step, which draws the overlay pass.
    unsigned effects = 0;         // Effect groups' steps.
    unsigned additive = 0;        // Steps for additive (blend 2) effects.
    unsigned billboard = 0;       // Steps for billboard (blend 5) effects.
    unsigned effect_winding = 0;  // Steps that sort the faces of blend 1 effects.
};

// A layer's colour round as prepare_layer_colour gathers it.
struct ColourRound {
    const LayerColourDraw& draw;    // The round.
    PreparedLayerColour& prepared;  // What it gathers.
    bool mobys;                     // Whether the layer is the mobys'.
    bool profile;                   // Whether the material setup is timed.
    bool solid;                     // Whether the solid pass draws.
    bool cutout;                    // Whether the cutout pass draws.
    bool translucent;               // Whether the blended pass draws.
    bool authored;                  // Whether enhanced materials draw.
    bool enhanced;                  // Whether enhanced rendering reads emission images.
    bool terrain_pvs;               // Whether PVS-culled terrain reads compact streams.
    MobyPassMasks masks;            // The moby steps' masks.
    std::chrono::steady_clock::duration material_time{};  // The material setup time.
};

// One group of a colour round, as prepare_group_colour gathers it.
struct GroupColour {
    DrawGroup& group;                                // The group.
    PreparedDrawGroup& draw_group;                   // Its run of prepared materials.
    const renderer::GpuCullView& view;               // The camera's culling.
    unsigned opaque_passes;                          // The opaque passes it draws.
    unsigned blended_pass;                           // Its blended pass, or 0.
    unsigned overlay_pass;                           // Its overlay pass, or 0.
    bool sort_faces;                                 // Whether it draws sorted faces.
    const RepairedWinding* repair;                   // Its repaired winding, read; or null.
    std::vector<renderer::RasterBuffer>& geometry;   // The buffers its passes read.
    std::vector<renderer::RasterTexture>& textures;  // The images its passes read.
    MeshBuffers buffers;                             // Its model's mesh buffers.
};

struct FogUniforms {
    std::array<float, 4> colour;
    std::array<float, 4> params;
};

}  // namespace openrac::scene
