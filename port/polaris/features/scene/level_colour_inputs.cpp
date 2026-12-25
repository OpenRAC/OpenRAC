// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The colour passes' inputs, gathered before a layer is recorded (LevelScene): the buffers, the images
// and the materials each group's draws read.

#include <algorithm>
#include <bit>
#include <chrono>

#include "common/stats.h"
#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/moby_passes.h"

namespace openrac::scene {

using namespace render_detail;

namespace {

// The draw passes a layer's materials take, as bits of a mask: opaque solid, alpha-tested cutout
// and blended.
constexpr unsigned kSolidPass = 1u << 0;
constexpr unsigned kCutoutPass = 1u << 1;
constexpr unsigned kBlendedPass = 1u << 2;

// Adds buffer `name` of `bytes` to `buffers`, for a pass to read; `instanced` for a per-instance
// stream.
void add_raster_buffer(
    std::vector<renderer::RasterBuffer>& buffers,
    unsigned name,
    std::size_t bytes,
    bool instanced = false
) {
    // An empty or missing buffer gives the pass nothing to read.
    if (name && bytes) {
        buffers.push_back({name, bytes, instanced});
    }
}

// The passes a static layer's primitive draws by its material: authored glass the blended one,
// metal none, a cutout material the cutout and blended ones, the rest the solid one.
unsigned static_material_passes(bool glass, const Material& material) {
    // Authored glass draws blended.
    if (glass) {
        return kBlendedPass;
    }

    // Metal draws in the shine pass, not here.
    if (material.metal) {
        return 0u;
    }

    return material.cutout ? kCutoutPass | kBlendedPass : kSolidPass;
}

// Publishes one colour round's material setup time, `time`, as a gauge named for `phase`:
// negative for the late round, else phase 0 or 1.
void publish_material_setup(int phase, std::chrono::steady_clock::duration time) {
    // One sample per colour round, independent of the number of visible groups.
    static constexpr const char* kNames[] = {
        "mobys material setup phase 0 ms",
        "mobys material setup phase 1 ms",
        "mobys material setup late ms",
    };

    stats::add_gauge(
        kNames[phase < 0 ? 2 : phase], std::chrono::duration<double, std::milli>(time).count()
    );
}

}  // namespace

bool LevelScene::terrain_primitive_visible(
    const Primitive& primitive, const Pvs::Mask& mask
) const {
    // A terrain fragment of another chunk than the one drawn is hidden.
    if (primitive.terrain_fragment >= 0 && m_terrain_chunk >= 0
        && primitive.terrain_chunk != m_terrain_chunk) {
        return false;
    }

    const auto fragment = static_cast<std::size_t>(primitive.terrain_fragment);

    return (fragment >= m_terrain_far.size() || !m_terrain_far[fragment])
           && Pvs::visible(mask, primitive.occlusion);
}

// Builds a compact stream only when the terrain visibility mask changes.
const PvsModel& LevelScene::prepare_terrain_indices(
    std::uint32_t model, const Pvs::Mask& mask, bool filter
) {
    auto& cached = m_pvs_models[model];

    // The compact stream is rebuilt only when the mask changed or was never built.
    if (!cached.valid || cached.mask != mask || cached.filter != filter) {
        cached.primitives.clear();
        cached.rejected = 0;
        cached.index_bytes = 0;
        std::vector<std::uint32_t> visible_indices;

        // Keep the visible primitives, their indices copied one after another.
        for (const auto& primitive : m_models[model].primitives) {
            // A primitive the mask hides is counted as rejected.
            if (filter && !terrain_primitive_visible(primitive, mask)) {
                ++cached.rejected;
                continue;
            }

            auto kept = primitive;

            kept.first_index = static_cast<std::uint32_t>(visible_indices.size());
            visible_indices.insert(
                visible_indices.end(),
                m_cpu_indices.begin() + primitive.first_index,
                m_cpu_indices.begin() + primitive.first_index + primitive.index_count
            );
            cached.primitives.push_back(kept);
        }

        // LOD indices also need packing to preserve contiguous material and depth draw ranges.
        if ((cached.rejected || m_terrain_lod_active) && !visible_indices.empty()) {
            cached.index_bytes = visible_indices.size() * sizeof(std::uint32_t);
            cached.indices
                .write(renderer::gpu::bytes_of(visible_indices), renderer::gpu::Usage::Stream);
        }

        cached.mask = mask;
        cached.filter = filter;
        cached.valid = true;
    }

    return cached;
}

// Prepares sources available to a layer's existing material and visibility passes.
renderer::RasterInputs LevelScene::classic_colour_inputs(
    Layer layer, renderer::RenderState& state, const renderer::GpuCullView& view, bool inspection
) {
    const auto index = static_cast<std::size_t>(layer);

    const bool authored =
        !state.depth_prepass && m_lighting && m_lighting->enhanced_materials_enabled();
    const ClassicInputsPass pass{layer, state, view, inspection, authored};

    m_classic_geometry.clear();
    m_classic_textures.clear();
    m_classic_material_images.clear();
    add_raster_buffer(m_classic_geometry, m_vertices.id(), m_vertex_count * sizeof(Vertex));

    // Both position layouts share the same mesh data, but only an enabled stream is bound.
    if (m_position_stream) {
        add_raster_buffer(m_classic_geometry, m_positions.id(), m_vertex_count * 3 * sizeof(float));
    }

    add_raster_buffer(
        m_classic_geometry, m_indices.id(), m_index_buffer_words * sizeof(std::uint32_t)
    );

    // Each group the colour pass draws gives its buffers and material images.
    for (std::size_t i = 0; i < m_groups[index].size(); ++i) {
        const auto& group = m_groups[index][i];

        // A group with no instances, or hidden from the colour pass, gives nothing.
        if (group.count && m_colour_visible[index][i]) {
            add_classic_group_inputs(pass, group);
        }
    }

    finish_classic_inputs(layer, state);

    return {m_classic_geometry, m_classic_textures, renderer::ColourAttachments::ColourDepth};
}

// Adds what one group of the pass's layer reads to the classic lists.
void LevelScene::add_classic_group_inputs(const ClassicInputsPass& pass, const DrawGroup& group) {
    const auto& materials = m_classic_materials[group.model];

    // The colour pass reads the model's repaired winding copy too, when it has one.
    if (!pass.state.depth_prepass && group.model < m_repaired_winding.size()) {
        const auto& repair = m_repaired_winding[group.model];

        add_raster_buffer(m_classic_geometry, repair.buffer.id(), repair.bytes);
    }

    // Vulkan's GPU-driven draws bind the output of the culler in the backend; a CPU-culled group
    // that neither visible list reaches draws nothing.
    if (!group.gpu_camera && !add_classic_instance_buffers(pass, group, materials)) {
        return;
    }

    // The opaque model has reordered indices but uses the same set of materials.
    if (pass.layer == Layer::Terrain && (pass.view.use_pvs || m_terrain_lod_active)) {
        const auto& original =
            prepare_terrain_indices(group.model, pass.view.pvs, pass.view.use_pvs);

        add_raster_buffer(m_classic_geometry, original.indices.id(), original.index_bytes);

        // The terrain's sorted opaque copy gets its own compact stream.
        if (group.model < m_opaque.size() && m_opaque[group.model] != group.model) {
            const auto& sorted =
                prepare_terrain_indices(m_opaque[group.model], pass.view.pvs, pass.view.use_pvs);

            add_raster_buffer(m_classic_geometry, sorted.indices.id(), sorted.index_bytes);
        }
    }

    add_classic_material_images(pass, group, materials);
}

// Adds a CPU-culled group's visible instance streams; false when it draws nothing.
bool LevelScene::add_classic_instance_buffers(
    const ClassicInputsPass& pass, const DrawGroup& group, const ClassicMaterials& materials
) {
    const bool mobys = pass.layer == Layer::Mobys;
    // CPU draws select the same prepared stream as the VAO in draw_visible_layer.
    const int camera_count = pass.view.plane_count ? group.camera_count : 0;

    // Only the late cutout and metal draws use the wider visibility when culling.
    const bool draws_broad = mobys
                                 ? !m_sweep_moby_blended_off && (materials.metal || pass.authored)
                                 : !m_sweep_translucent_off && (materials.cutout || pass.authored);
    const int pvs_count =
        !pass.view.plane_count || (!pass.state.depth_prepass && !pass.inspection && draws_broad)
            ? group.pvs_count
            : 0;

    // A group that neither visible list reaches draws nothing.
    if (!camera_count && !pvs_count) {
        return false;
    }

    add_raster_buffer(
        m_classic_geometry,
        camera_count == group.count ? group.instances.id() : group.camera_instances.id(),
        static_cast<std::size_t>(camera_count) * sizeof(InstanceData),
        true
    );
    add_raster_buffer(
        m_classic_geometry,
        pvs_count == group.count ? group.instances.id() : group.pvs_instances.id(),
        static_cast<std::size_t>(pvs_count) * sizeof(InstanceData),
        true
    );

    return true;
}

// Adds the images the group's materials sample.
void LevelScene::add_classic_material_images(
    const ClassicInputsPass& pass, const DrawGroup& group, const ClassicMaterials& materials
) {
    const bool mobys = pass.layer == Layer::Mobys;
    const bool depth_prepass = pass.state.depth_prepass;

    // Each material slot of the group adds its image.
    for (const int slot : materials.slots) {
        const auto& original = m_materials[static_cast<std::size_t>(slot)];

        // The depth prepass reads no metal material's image, and in static layers only the
        // cutout ones'.
        if (depth_prepass && (original.metal || (!mobys && !original.cutout))) {
            continue;
        }

        const auto& material =
            m_lighting && !depth_prepass
                ? m_lighting->resolve_material(material_model(group.model), slot, original)
                : original;
        m_classic_material_images.push_back(
            material.image >= 0 ? m_textures[static_cast<std::size_t>(material.image)] : m_white
        );
    }
}

// Keeps each classic buffer and image once and adds the layer's own textures.
void LevelScene::finish_classic_inputs(Layer layer, renderer::RenderState& state) {
    std::ranges::sort(m_classic_geometry, {}, &renderer::RasterBuffer::name);
    const auto distinct_buffers =
        std::ranges::unique(m_classic_geometry, {}, &renderer::RasterBuffer::name);
    m_classic_geometry.erase(distinct_buffers.begin(), distinct_buffers.end());
    std::ranges::sort(m_classic_material_images);
    const auto unique = std::ranges::unique(m_classic_material_images);

    m_classic_material_images.erase(unique.begin(), unique.end());

    // Each distinct image becomes a texture the pass can sample, with its mip levels.
    for (auto image : m_classic_material_images) {
        const auto [name, mips] = state.textures.prepare_draw_texture(image);
        m_classic_textures.push_back({name, mips});
    }

    m_classic_textures.push_back({m_lights.id()});

    // Mobys also read the joint palette.
    if (layer == Layer::Mobys) {
        m_classic_textures.push_back({m_palette.id()});
    }

    // The colour pass reads the ambient visibility too; the prepass does not.
    if (!state.depth_prepass) {
        m_classic_textures.push_back({state.surface_lighting.ambient_visibility});
    }
}

bool LevelScene::colour_material_visible(
    const Primitive& primitive, const Material& material, std::uint32_t model, bool authored
) const {
    const bool original =
        authored
        && m_lighting->material_original(material_model(model), primitive.appearance_slot());
    return material_pass_visible(primitive, material, authored, original);
}

// Empties the colour inputs and prepared bindings of the last round.
void LevelScene::clear_colour_inputs() {
    m_classic_geometry.clear();
    m_classic_textures.clear();
    m_moby_effect_geometry.clear();
    m_moby_effect_textures.clear();
    m_moby_overlay_geometry.clear();
    m_moby_overlay_textures.clear();
    m_prepared_materials.clear();
    m_prepared_draw_groups.clear();
}

PreparedLayerColour LevelScene::prepare_layer_colour(const LayerColourDraw& draw) {
    const Layer layer = draw.layer;
    const renderer::RenderState& state = draw.state;
    const bool colour_batch = draw.colour_batch;
    const auto index = static_cast<std::size_t>(layer);

    clear_colour_inputs();
    PreparedLayerColour prepared{};
    const bool mobys = layer == Layer::Mobys;

    ColourRound round{
        draw,
        prepared,
        mobys,
        profiles_moby_colour(layer),
        mobys || !colour_batch || state.opaque_colour_phase == 0,
        !mobys && (!colour_batch || state.opaque_colour_phase == 1),
        !mobys && (!colour_batch || state.opaque_colour_phase < 0) && !m_sweep_translucent_off,
        m_lighting && m_lighting->enhanced_materials_enabled(),
        renderer::enhanced_rendering_available(),
        layer == Layer::Terrain && (draw.view.use_pvs || m_terrain_lod_active),
        {},
        {}
    };

    // Mobys sort their pass steps into masks of which steps each kind of group draws.
    if (mobys) {
        round.masks = moby_pass_masks(draw);
    }

    // Each group records the material passes it draws, in order.
    for (std::size_t i = 0; i < m_groups[index].size(); ++i) {
        prepare_group_colour(round, i);
    }

    m_prepared_draw_groups.emplace_back(m_prepared_materials.size());
    prepared.inputs = finish_colour_inputs(m_classic_geometry, m_classic_textures, mobys, state);

    // The effect groups get their own inputs when any effect step draws.
    if (prepared.passes & round.masks.effects) {
        prepared.effect_inputs =
            finish_colour_inputs(m_moby_effect_geometry, m_moby_effect_textures, mobys, state);
    }

    // The overlay groups get their own inputs when the overlay pass draws.
    if (prepared.passes & round.masks.overlay) {
        prepared.overlay_inputs =
            finish_colour_inputs(m_moby_overlay_geometry, m_moby_overlay_textures, mobys, state);
    }

    // The material setup time goes to the stats only when moby colour is profiled.
    if (round.profile) {
        publish_material_setup(state.opaque_colour_phase, round.material_time);
    }

    return prepared;
}

// The masks of the moby steps this colour round draws.
MobyPassMasks LevelScene::moby_pass_masks(const LayerColourDraw& draw) const {
    const auto moby_steps = moby_colour_steps(draw.input.opaque_effects);

    const bool skip_non_glow =
        renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip);
    MobyPassMasks masks;

    // Each step is one bit, by its index.
    for (std::size_t i = 0; i < moby_steps.size(); ++i) {
        const auto& step = moby_steps[i];
        const bool blended = step.pass == kMobyTranslucent;
        const bool opaque = step.pass == kMobySolid || step.opacity_split > 0;

        // A step turned off by a sweep switch, or not in this round, takes no bit.
        if ((blended ? m_sweep_translucent_off : !opaque && m_sweep_moby_blended_off)
            || !runs_colour_step(
                draw.colour_batch, draw.state.opaque_colour_phase, opaque, false
            )) {
            continue;
        }

        add_moby_step(masks, step, 1u << i, skip_non_glow);
    }

    return masks;
}

// Adds moby step `step`, bit `bit`, to `masks`.
void LevelScene::add_moby_step(
    MobyPassMasks& masks, const MobyPassStep& step, unsigned bit, bool skip_non_glow
) {
    const bool glow = step.pass == kMobyGlow;

    // The metal step draws the overlay pass, apart from the others.
    if (step.pass == kMobyMetal) {
        masks.overlay = bit;
        return;
    }

    // Effect steps go to the effect masks by the blend modes they take.
    if (step.pass == kMobyEffects) {
        masks.effects |= bit;

        // The step runs for additive (blend 2) effects.
        if (runs_moby_effect_step(step, 2)) {
            masks.additive |= bit;
        }

        // The step runs for billboard (blend 5) effects.
        if (runs_moby_effect_step(step, 5)) {
            masks.billboard |= bit;
        }

        // The step sorts the faces of blend 1 effects.
        if (sorts_moby_effect_faces(step, 1)) {
            masks.effect_winding |= bit;
        }

        return;
    }

    masks.passes |= bit;

    // The translucent steps are kept on their own.
    if (step.pass == kMobyTranslucent) {
        masks.translucent |= bit;
    }

    // A glow step with an opacity split draws in the opaque pass.
    if (glow && step.opacity_split > 0) {
        masks.opaque_glow |= bit;
    }

    // A glow step draws only the glow when non-glow drawing is skipped or the step is split.
    if (glow && (skip_non_glow || step.opacity_split > 0)) {
        masks.glow_only |= bit;
    }
}

// The steps a visible moby group draws by its blend mode; the opaque glow steps are dropped when
// no instance of it has an ambient alpha above one half.
unsigned LevelScene::moby_group_passes(const MobyPassMasks& masks, const DrawGroup& group) {
    unsigned passes = masks.effects;

    // Each blend mode takes its own set of steps.
    switch (group.blend) {
        case 0:
            passes = masks.passes;
            break;
        case 2:
            passes = masks.additive;
            break;
        case 5:
            passes = masks.billboard;
            break;
        default:
            break;
    }

    // The opaque glow steps are dropped when no instance of the group has an ambient alpha above
    // one half.
    if ((passes & masks.opaque_glow) && !group.cpu_instances.empty()
        && std::ranges::none_of(group.cpu_instances, [](const InstanceData& instance) {
               return instance.moby_ambient[3] > .5f;
           })) {
        passes &= ~masks.opaque_glow;
    }

    return passes;
}

// Gathers group `i`'s material passes, streams and images for the colour round.
void LevelScene::prepare_group_colour(ColourRound& round, std::size_t i) {
    const auto index = static_cast<std::size_t>(round.draw.layer);
    auto& draw_group = m_prepared_draw_groups.emplace_back(m_prepared_materials.size());
    auto& group = m_groups[index][i];

    // Hidden groups, and blended groups of static layers, draw nothing here.
    if (!m_colour_visible[index][i] || (!round.mobys && group.blend != 0)) {
        return;
    }

    const auto& view = round.draw.view;
    const int opaque_count = view.plane_count ? group.camera_count : group.pvs_count;

    const int translucent_count =
        view.plane_count && round.draw.inspection ? group.camera_count : group.pvs_count;
    unsigned opaque_passes =
        opaque_count ? (round.solid ? kSolidPass : 0u) | (round.cutout ? kCutoutPass : 0u) : 0u;

    // A visible moby draws the steps its blend mode takes.
    if (round.mobys && opaque_count) {
        opaque_passes = moby_group_passes(round.masks, group);
    }

    const unsigned blended_pass = round.translucent && translucent_count ? kBlendedPass : 0u;
    // Chrome and glass use the broader PVS population unless inspecting the camera frustum.
    const unsigned overlay_pass = translucent_count ? round.masks.overlay : 0u;

    // A group with no pass left draws nothing.
    if (!(opaque_passes | blended_pass | overlay_pass)) {
        return;
    }

    // Ordinary moby passes and the effects passes use disjoint blend groups.
    const bool effect_group = group.blend != 0;

    GroupColour colour{
        group,
        draw_group,
        view,
        opaque_passes,
        blended_pass,
        overlay_pass,
        group_sorts_faces(round, group, opaque_passes, blended_pass),
        nullptr,
        effect_group ? m_moby_effect_geometry : m_classic_geometry,
        effect_group ? m_moby_effect_textures : m_classic_textures,
        {}
    };

    finish_group_colour(round, colour);
}

// Whether `group` draws sorted faces this round: its blended pass, the moby translucent step, or
// an effect step that sorts blend 1 or 3 faces.
bool LevelScene::group_sorts_faces(
    const ColourRound& round, const DrawGroup& group, unsigned opaque_passes, unsigned blended_pass
) {
    const bool sort_effect_faces =
        (opaque_passes & round.masks.effect_winding) && (group.blend == 1 || group.blend == 3);

    return blended_pass || (opaque_passes & round.masks.translucent) || sort_effect_faces;
}

// Gathers a group's material slots, then its streams and its materials' images.
void LevelScene::finish_group_colour(ColourRound& round, GroupColour& colour) {
    const DrawGroup& group = colour.group;

    colour.repair = (colour.sort_faces || colour.overlay_pass)
                            && round.draw.input.transparent_back_faces_first
                            && group.model < m_repaired_winding.size()
                            && m_repaired_winding[group.model].buffer.id() != 0
                        ? &m_repaired_winding[group.model]
                        : nullptr;
    m_prepared_material_slots.clear();
    gather_group_slots(round, colour);

    // A group with no visible material draws nothing.
    if (m_prepared_material_slots.empty()) {
        return;
    }

    round.prepared.passes |= colour.draw_group.passes;
    std::ranges::sort(m_prepared_material_slots);
    const auto unique = std::ranges::unique(m_prepared_material_slots);

    m_prepared_material_slots.erase(unique.begin(), unique.end());
    colour.buffers = buffers_of(group.model);
    gather_group_streams(round, colour);
    using Clock = std::chrono::steady_clock;
    const auto material_start = round.profile ? Clock::now() : Clock::time_point{};

    prepare_group_materials(round, colour);

    // The material setup time is added up only when moby colour is profiled.
    if (round.profile) {
        round.material_time += Clock::now() - material_start;
    }
}

// Gathers the material slots of a group's primitives that draw this round: PVS-culled terrain
// reads compact index streams; other layers read their models whole.
void LevelScene::gather_group_slots(ColourRound& round, GroupColour& colour) {
    const auto model = colour.group.model;

    // Other layers than PVS-culled terrain read their models whole.
    if (!round.terrain_pvs) {
        gather_material_slots(
            round,
            colour,
            m_models[model].primitives,
            colour.opaque_passes | colour.blended_pass | colour.overlay_pass
        );
        return;
    }

    // The solid and cutout rounds use material-sorted indices. The translucent
    // round keeps the original order, or filters repaired winding in place.
    // Opaque passes read the sorted copy of the model, when it has one.
    if (colour.opaque_passes) {
        gather_compact_slots(
            round, colour, model < m_opaque.size() ? m_opaque[model] : model, colour.opaque_passes
        );
    }

    // The translucent pass keeps the stored order: with a winding repair, the full model is
    // filtered in place; else the compact stream serves.
    if (colour.blended_pass && colour.repair) {
        gather_material_slots(
            round, colour, m_models[model].primitives, colour.blended_pass, round.draw.view.use_pvs
        );
    } else if (colour.blended_pass) {
        // The compact stream serves.
        gather_compact_slots(round, colour, model, colour.blended_pass);
    }
}

// Gathers the slots of terrain model `model`'s compact stream for `passes`, and the stream.
void LevelScene::gather_compact_slots(
    ColourRound& round, GroupColour& colour, std::uint32_t model, unsigned passes
) {
    const auto& cached =
        prepare_terrain_indices(model, round.draw.view.pvs, round.draw.view.use_pvs);

    round.prepared.rejected_primitives +=
        static_cast<std::uint64_t>(cached.rejected) * std::popcount(passes);

    // A model with every primitive hidden has no compact buffer.
    if (cached.index_bytes) {
        colour.geometry.push_back({cached.indices.id(), cached.index_bytes});
    }

    gather_material_slots(round, colour, cached.primitives, passes);
}

// Adds the passes each of `primitives` draws of `passes` to the group, and its material slot once
// per run of primitives that draw it; with `filter_terrain` the terrain primitives the PVS hides
// are counted and skipped.
void LevelScene::gather_material_slots(
    ColourRound& round,
    GroupColour& colour,
    std::span<const Primitive> primitives,
    unsigned passes,
    bool filter_terrain
) {
    // Each primitive with a visible material adds the passes it draws, and its material slot.
    for (const auto& primitive : primitives) {
        // Terrain primitives the PVS hides are counted and skipped.
        if (filter_terrain && !terrain_primitive_visible(primitive, round.draw.view.pvs)) {
            ++round.prepared.rejected_primitives;
            continue;
        }

        const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

        // Empty primitives, and ones whose material the colour pass hides, add nothing.
        if (primitive.index_count == 0
            || !colour_material_visible(primitive, material, colour.group.model, round.authored)) {
            continue;
        }

        const unsigned active = primitive_passes(round, colour.group, primitive, passes);

        colour.draw_group.passes |= active;

        // A material adds its slot once per run of primitives that draw it.
        if (active
            && (m_prepared_material_slots.empty()
                || m_prepared_material_slots.back() != primitive.material)) {
            m_prepared_material_slots.push_back(primitive.material);
        }
    }
}

// The passes of `passes` that `primitive` of `group` draws: mobys draw glass and metal only in
// the overlay pass, and the rest by what each step needs; static layers by its material.
unsigned LevelScene::primitive_passes(
    const ColourRound& round, const DrawGroup& group, const Primitive& primitive, unsigned passes
) const {
    const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

    const bool glass =
        round.authored
        && m_lighting->material_glass(material_model(group.model), primitive.material);
    const auto& masks = round.masks;

    // Static layers draw by the material's kind.
    if (!round.mobys) {
        return passes & static_material_passes(glass, material);
    }

    // Glass and metal keep only the overlay pass; other materials lose it.
    if (glass || material.metal) {
        return passes & masks.overlay;
    }

    unsigned active = passes & ~masks.overlay;

    // The glow-only steps need a glow vertex.
    if (!primitive.glow_vertices) {
        active &= ~masks.glow_only;
    }

    // The translucent step draws only cutout materials.
    if (!material.cutout) {
        active &= ~masks.translucent;
    }

    return active;
}

// Adds the vertex, index and instance streams a group's passes read: the non-overlay passes read
// the camera list for opaque draws or inspection and the PVS list for blended ones; the overlay
// pass the camera list when inspecting, else the PVS list.
void LevelScene::gather_group_streams(const ColourRound& round, GroupColour& colour) {
    const auto& view = round.draw.view;
    const unsigned passes = colour.draw_group.passes;
    const bool inspection = round.draw.inspection;

    // The non-overlay passes read the camera list for opaque draws or inspection, and the PVS
    // list for blended ones.
    if (passes & ~round.masks.overlay) {
        const bool camera = view.plane_count && ((passes & colour.opaque_passes) || inspection);
        const bool broad = !view.plane_count || ((passes & colour.blended_pass) && !inspection);

        gather_group_geometry(colour, colour.geometry, camera, broad, colour.sort_faces);
    }

    // The overlay pass reads the camera list when inspecting, else the PVS list.
    if (passes & round.masks.overlay) {
        const bool camera = view.plane_count && inspection;

        gather_group_geometry(colour, m_moby_overlay_geometry, camera, !camera, true);
    }
}

// Adds a group's mesh streams to `inputs`, its repaired winding when `winding`, and its camera
// (`camera`) and PVS (`broad`) instance lists; a GPU-culled group reads its instances from the
// culler.
void LevelScene::gather_group_geometry(
    GroupColour& colour,
    std::vector<renderer::RasterBuffer>& inputs,
    bool camera,
    bool broad,
    bool winding
) {
    const auto& buffers = colour.buffers;
    auto& group = colour.group;

    inputs.push_back({buffers.vertices, buffers.vertex_count * sizeof(Vertex)});
    inputs.push_back({buffers.indices, buffers.index_count * sizeof(std::uint32_t)});

    // The packed positions are read only when the position stream is on and the chunk has them.
    if (m_position_stream && buffers.positions) {
        inputs.push_back({buffers.positions, buffers.vertex_count * 3 * sizeof(float)});
    }

    // Sorted faces read the repaired winding copy.
    if (colour.repair && winding) {
        inputs.push_back({colour.repair->buffer.id(), colour.repair->bytes});
    }

    // GPU-culled groups read their instances from the culler, so they add no instance buffers.
    // The indirect backend owns the GPU streams and their compute-to-draw barriers. The broad
    // list is culled on the GPU too, once, without the camera planes.
    if (group.gpu_camera && broad && !group.gpu_pvs) {
        auto broad_view = colour.view;

        broad_view.plane_count = 0;
        group.gpu_pvs = gpu_batch(group, broad_view);
    }

    // A GPU-culled group adds no instance buffers.
    if (group.gpu_camera) {
        return;
    }

    // The camera-culled instances, when the pass reads them.
    if (camera) {
        inputs.push_back(
            {group.camera_count == group.count ? group.instances.id() : group.camera_instances.id(),
             static_cast<std::size_t>(group.camera_count) * sizeof(InstanceData),
             true}
        );
    }

    // The PVS-culled instances, when the pass reads them.
    if (broad) {
        inputs.push_back(
            {group.pvs_count == group.count ? group.instances.id() : group.pvs_instances.id(),
             static_cast<std::size_t>(group.pvs_count) * sizeof(InstanceData),
             true}
        );
    }
}

// Prepares the colour, emission and upscaled images of each of a group's material slots.
void LevelScene::prepare_group_materials(const ColourRound& round, const GroupColour& colour) {
    const auto& input = round.draw.input;
    auto& state = round.draw.state;
    const auto model = colour.group.model;

    // Each material slot adds its colour, emission and upscaled images.
    for (const int slot : m_prepared_material_slots) {
        const auto& original = m_materials[static_cast<std::size_t>(slot)];

        const bool glass = round.mobys && round.authored
                           && m_lighting->material_glass(material_model(model), slot);

        auto& material_textures =
            round.mobys && (glass || original.metal) ? m_moby_overlay_textures : colour.textures;
        const auto& material =
            m_lighting ? m_lighting->resolve_material(material_model(model), slot, original)
                       : original;
        const auto texture = material.image >= 0 ? m_textures[material.image] : m_white;

        const auto colours = state.textures.prepare_texture_colours(
            texture, input.texture_filter, !material.clamp_s, !material.clamp_t
        );
        unsigned emission = 0;

        // With enhanced rendering, the emission image is read too, white when there is none.
        if (round.enhanced) {
            const auto image =
                material.emission_image >= 0 ? m_textures[material.emission_image] : m_white;
            emission = state.textures.gpu_texture(image);
            material_textures.push_back({emission, 1, "material emission"});
        }

        material_textures.push_back({colours.source, 1, "material colour"});

        // An upscaled copy of the colour image is read too, when one exists.
        if (colours.upscaled) {
            material_textures.push_back({colours.upscaled, 1, "upscaled material colour"});
        }

        m_prepared_materials.push_back(
            {slot,
             &material,
             m_lighting ? m_lighting->material_variant(material_model(model), slot) : 0,
             colours,
             emission,
             glass}
        );
    }
}

// Sorts `geometry` and `textures` each once, with the light sets, the ambient visibility and, for
// `mobys`, the joint palette added: the inputs of a colour pass.
renderer::RasterInputs LevelScene::finish_colour_inputs(
    std::vector<renderer::RasterBuffer>& geometry,
    std::vector<renderer::RasterTexture>& textures,
    bool mobys,
    const renderer::RenderState& state
) const {
    std::ranges::sort(geometry, {}, &renderer::RasterBuffer::name);
    const auto buffers = std::ranges::unique(geometry, {}, &renderer::RasterBuffer::name);

    geometry.erase(buffers.begin(), buffers.end());
    textures.push_back({m_lights.id(), 1, "light sets"});
    textures.push_back({state.surface_lighting.ambient_visibility, 1, "ambient visibility"});

    // Mobys read the joint palette, once it exists.
    if (mobys && m_palette.id()) {
        textures.push_back({m_palette.id(), 1, "moby joint palette"});
    }

    std::ranges::sort(textures, {}, &renderer::RasterTexture::name);
    const auto images = std::ranges::unique(textures, {}, &renderer::RasterTexture::name);

    textures.erase(images.begin(), images.end());

    return {geometry, textures, renderer::ColourAttachments::ColourDepth};
}

}  // namespace openrac::scene
