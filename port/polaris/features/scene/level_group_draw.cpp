// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The groups of one step (LevelScene): which are drawn, the runs of primitives with one material, and
// each run's material and draw.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <stdexcept>

#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/moby_passes.h"
#include "polaris/features/world/gs_pass.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::scene {

using renderer::gpu::Compare;
using renderer::gpu::Factor;
using namespace render_detail;

namespace {

using ProfileClock = std::chrono::steady_clock;

// The blended moby's TEST_1 reference (mesh.frag's split): AREF 0x08 while it fades at its draw
// distance (blend 3), a fading shrub's 0x0C (4), none for a billboard's second pass (5: ATST NEVER,
// colour only), else the world's 0x60.
int effect_reference(int blend) {
    // Each fading or billboard blend has its own reference; the rest the world's.
    switch (blend) {
        case 3:
            return renderer::world::kArefMobyFading;
        case 4:
            return renderer::world::kArefShrubFading;
        case 5:
            return 0x100;
        default:
            return renderer::world::kArefWorld;
    }
}

}  // namespace

// One group drawn in a step: its instances and the run of primitives being joined.
struct LevelScene::VisibleGroup {
    DrawGroup& g;                             // The group.
    std::size_t gi = 0;                       // Its index in the layer.
    bool culled = false;                      // It draws its camera-culled list.
    int instances = 0;                        // The instances it draws.
    bool group_rigid = false;                 // It draws with the rigid prepass program.
    renderer::GpuInstanceBatch batch{};       // Its GPU-culled batch.
    const RepairedWinding* repair = nullptr;  // Its model's repaired faces, if sorted.
    bool filter_repaired_terrain = false;     // Repaired terrain filtered by the PVS here.
    bool compact_indices = false;             // It draws from a compact stream.
    std::uint32_t run_first = 0;              // The run's first draw index.
    std::uint32_t run_source_first = 0;       // Original range for layer selection.
    int run_short_base = -1;                  // Negative for the original 32-bit index stream.
    std::uint32_t run_count = 0;              // The run's index count.
    int run_material = -1;                    // The run's material.
    int previous_bulk_material = -1;          // The last opaque run's material (Vulkan stats).
    bool uv_scrolled = false;                 // It set a class texture scroll on the program.
};

// The bindings that pick one run's material.
struct LevelScene::RunMaterial {
    const Material& original;              // The level's material.
    const PreparedMaterialDraw* prepared;  // The prepared bindings, if any.
    bool enhanced = false;                 // The lighting's authored materials apply.
    std::uint64_t variant = 0;             // The material's variant.
};

// Draws each group `step` takes, timed into the breakdown when profiling.
void LevelScene::draw_step_groups(VisibleLayer& drawn, VisibleStep& step) {
    const CpuInterval recording(drawn.profile ? &drawn.breakdown.recording : nullptr);
    std::optional<vk::ScopedDrawSubmissionProfile> native_profile;

    // The backend's own breakdown of the submissions is kept too, per opaque or blended
    // step.
    if (drawn.profile) {
        native_profile.emplace(
            step.pass == kMobySolid ? drawn.breakdown.opaque : drawn.breakdown.blended
        );
    }

    // Count the groups the step looks at when profiling.
    if (drawn.profile) {
        drawn.breakdown.groups_seen += drawn.groups.size();
    }

    // Draw each group the step takes.
    for (std::size_t gi = 0; gi < drawn.groups.size(); ++gi) {
        draw_visible_group(drawn, step, gi);
    }
}

// Draws group `gi` when `step` takes it: its program and bindings, then its primitives in runs.
void LevelScene::draw_visible_group(VisibleLayer& drawn, VisibleStep& step, std::size_t gi) {
    VisibleGroup group{.g = drawn.groups[gi], .gi = gi};

    // A group the step leaves out draws nothing.
    if (!admits_visible_group(drawn, step, group)) {
        return;
    }

    group.group_rigid = step.rigid_prepass && !group.g.floats_on_water;

    // Count the groups let through when profiling.
    if (drawn.profile) {
        ++drawn.breakdown.groups_admitted;
    }

    CpuInterval group_bindings(drawn.profile ? &drawn.breakdown.groups : nullptr);

    use_group_program(drawn, step, group);
    set_group_uniforms(drawn, step, group);
    group.batch = group_batch(drawn, group);
    group_bindings.stop();
    draw_group_runs(drawn, step, group);

    // Put the scroll back to 0 so the next groups draw unmoved.
    if (group.uv_scrolled) {
        drawn.program->set("class_uv_scroll", 0.0f, 0.0f);
    }
}

// Whether `step` draws the group; sets which list it draws and its instance count.
bool LevelScene::admits_visible_group(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) const {
    const DrawGroup& g = group.g;
    const std::size_t gi = group.gi;

    // Hidden groups are skipped, and effect groups (blend not 0) draw only in the effect steps.
    if (!drawn.visible[gi] || (!step.metal && (g.blend != 0) != step.effects)) {
        return false;
    }

    // A prepared step skips the groups the preparation found nothing for.
    if (drawn.prepared && !(m_prepared_draw_groups[gi].passes & step.pass_bit)) {
        return false;
    }

    // The opaque glow step skips a group when no instance has an ambient alpha above one half.
    if (!drawn.prepared && step.opaque_fragment && step.pass == kMobyGlow
        && !g.cpu_instances.empty()
        && std::ranges::none_of(g.cpu_instances, [](const InstanceData& instance) {
               return instance.moby_ambient[3] > .5f;
           })) {
        return false;
    }

    // An added moby writes no depth: all of it is drawn in the second half.
    if (step.effects && !runs_moby_effect_step(step.moby_step, g.blend)) {
        return false;
    }

    // Inspection includes blended and chrome geometry in the selected frustum filter.
    group.culled = drawn.draw.view.plane_count
                   && (drawn.draw.inspection || (drawn.mobys ? !step.metal : step.pass <= 1));
    group.instances = group.culled ? g.camera_count : g.pvs_count;

    // A group whose culled list is empty draws nothing.
    if (!group.instances) {
        return false;
    }

    // The rigid prepass skips a model with no material in this pass.
    return !step.rigid_prepass || rigid_group_covered(drawn, step, g);
}

// Whether the rigid prepass draws `g`: its model has solid (1) or cutout (2) materials, as the
// step needs; counts the groups it skips.
bool LevelScene::rigid_group_covered(
    VisibleLayer& drawn, const VisibleStep& step, const DrawGroup& g
) const {
    const auto model = g.model < m_opaque.size() ? m_opaque[g.model] : g.model;

    // The model's prepass coverage tells whether it has solid (1) or cutout (2) materials.
    if (model < m_prepass_coverage.size()
        && !(m_prepass_coverage[model] & (step.solid ? 1u : 2u))) {
        ++drawn.empty_prepass_groups;
        return false;
    }

    return true;
}

// In the rigid prepass, switches to the group's depth program; then binds the group's deformation
// and, for a moby, its model's lighting data.
void LevelScene::use_group_program(
    VisibleLayer& drawn, VisibleStep& step, const VisibleGroup& group
) {
    const DrawGroup& g = group.g;

    // In the rigid prepass, floating groups draw with the step's own depth program.
    if (step.rigid_prepass) {
        const auto* depth_program = group.group_rigid ? step.rigid : step.depth_reference;

        // A program change forgets the material state.
        if (drawn.program != depth_program) {
            use_visible_shader(drawn, *depth_program, step.depth_matched, false);
            drawn.program = depth_program;
            drawn.forget_material();
            step.cutout = drawn.program->uniform("cutout");
            step.colour = drawn.program->uniform("material_colour");
        }
    }

    // The lighting sets the group's deformation, and the moby model's data for mobys.
    if (m_lighting) {
        m_lighting->bind_deformation(*drawn.program, g.floats_on_water);

        // A moby binds its model's own lighting data.
        if (drawn.mobys) {
            m_lighting->bind_moby_model(*drawn.program, g.model);
        }
    }
}

// The group's colour writes, blend and uniforms, and its vertex inputs.
void LevelScene::set_group_uniforms(
    const VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group
) const {
    const DrawGroup& g = group.g;
    const renderer::Shader& program = *drawn.program;

    const renderer::RenderState& state = drawn.draw.state;

    // A depth-only copy (blend 6) writes no colour, nor does a prepass without normals.
    step.how.channels =
        (drawn.mobys && g.blend == 6) || (state.depth_prepass && !state.prepass_normals)
            ? 0
            : renderer::gpu::kAllChannels;

    // Effect groups blend by their mode: added (blend 2) or over by alpha.
    if (step.effects && !step.opaque_fragment) {
        // Additive: the shader writes Cs * As (mesh.frag, effect_additive).
        step.how.blend.source = g.blend == 2 ? Factor::One : Factor::SourceAlpha;
        step.how.blend.target = g.blend == 2 ? Factor::One : Factor::OneMinusSourceAlpha;
    }

    program.set("effect_additive", step.effects && g.blend == 2 ? 1 : 0);
    const int reference = effect_reference(g.blend);

    program.set("effect_reference", static_cast<float>(reference) / 128.0f);
    program.set("probe_effect", g.blend == 2 ? 1 : 0);
    program.set("hero_shadow_receiver", g.hero_shadow_caster ? 1 : 0);
    program.set("moby_no_script_emission", g.no_script_emission ? 1 : 0);

    // A tie or shrub class merges its point lights at its centre (mesh.vert, point_lit 3); the
    // centre of its bounds stands in for the game's bounding sphere.
    if (!drawn.draw.state.depth_prepass && world_point_lit(drawn.draw.layer) == 3
        && g.model < m_models.size()) {
        // Only trust the box for rigid geometry whose class centres it contains.
        const bool unbounded = !g.bounded || g.floats_on_water
                               || std::any_of(
                                   g.cpu_instances.begin(),
                                   g.cpu_instances.end(),
                                   [](const auto& instance) { return instance.palette >= 0.f; }
                               );
        const auto& model = m_models[g.model];

        const std::array<float, 3> centre{
            (model.min[0] + model.max[0]) * .5f,
            (model.min[1] + model.max[1]) * .5f,
            (model.min[2] + model.max[2]) * .5f
        };
        const bool reaches = unbounded
                             || (scenery_point_lights_reach_box(m_point_lights, g.low, g.high)
                                 && std::any_of(
                                     g.cpu_instances.begin(),
                                     g.cpu_instances.end(),
                                     [&](const InstanceData& instance) {
                                         return scenery_point_lights_reach_centre(
                                             m_point_lights, centre, instance.matrix
                                         );
                                     }
                                 ));
        program.set("point_lit", reaches ? 3 : 0);

        if (reaches) {
            program.set("point_lit_centre", centre[0], centre[1], centre[2]);
        }
    }

    // A moby model's class texture scroll (mesh.vert). Programs hold 0 otherwise, so only a
    // scrolled group sets it (and draw_visible_group puts it back).
    if (drawn.mobys && g.model < m_uv_scroll.size()
        && m_uv_scroll[g.model] != std::array<float, 2>{}) {
        program.set("class_uv_scroll", m_uv_scroll[g.model][0], m_uv_scroll[g.model][1]);
        group.uv_scrolled = true;
    }

    program.set(
        "gameplay_rim_enabled", drawn.mobys && g.gameplay_essential && m_gameplay_rim[0] > 0 ? 1 : 0
    );
    renderer::gpu::use_inputs(group_inputs(group));
}

// The vertex inputs of the list the group draws: all its instances, the camera-culled ones or the
// PVS ones.
unsigned LevelScene::group_inputs(const VisibleGroup& group) {
    const DrawGroup& g = group.g;

    // A group drawing all its instances uses its own.
    if (group.instances == g.count) {
        return g.inputs.id();
    }

    return (group.culled ? g.camera_inputs : g.pvs_inputs).id();
}

// The group's GPU-culled batch: the camera list, or when drawn without it the broad list, culled
// on the GPU once without the camera planes and kept.
renderer::GpuInstanceBatch LevelScene::group_batch(const VisibleLayer& drawn, VisibleGroup& group) {
    DrawGroup& g = group.g;
    auto batch = g.gpu_camera;

    // GPU-culled groups drawn without the camera list read the broad list instead.
    if (batch && !group.culled) {
        // The broad list is culled on the GPU once, without the camera planes, and kept.
        if (!g.gpu_pvs) {
            auto broad = drawn.draw.view;

            broad.plane_count = 0;
            g.gpu_pvs = gpu_batch(g, broad);
        }

        batch = g.gpu_pvs;
    }

    return batch;
}

// Draws the group's primitives that `step` takes: primitives that follow one another in the index
// buffer with one material are one draw, the same triangles in the same order in one call.
void LevelScene::draw_group_runs(VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group) {
    const DrawGroup& g = group.g;
    const renderer::GpuCullView& gpu_view = drawn.draw.view;

    group.repair = drawn.draw.input.transparent_back_faces_first
                           && g.model < m_repaired_winding.size()
                           && m_repaired_winding[g.model].buffer.id() != 0
                       ? &m_repaired_winding[g.model]
                       : nullptr;
    group.filter_repaired_terrain =
        group.repair && step.translucent && gpu_view.use_pvs && drawn.draw.layer == Layer::Terrain;
    const auto* primitives = group_primitives(drawn, step, group);

    // Count the primitives the group looks at when profiling.
    if (drawn.profile) {
        drawn.breakdown.primitives_seen += primitives->size();
    }

    // Join the primitives the step draws into runs of one material and adjacent indices.
    for (const Primitive& p : *primitives) {
        add_run_primitive(drawn, step, group, p);
    }

    flush_run(drawn, step, group);

    // The level's index buffer is bound again after a compact stream.
    if (group.compact_indices) {
        renderer::gpu::use_indices(m_indices.id());
    }
}

// The primitives the group draws: its model's, in material order for a static layer's opaque
// passes (m_opaque), or PVS-culled terrain's compact stream, whose index buffer it binds.
const std::vector<Primitive>* LevelScene::group_primitives(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) {
    const DrawGroup& g = group.g;
    const renderer::GpuCullView& gpu_view = drawn.draw.view;

    // The opaque pass of a static layer in material order (m_opaque).
    const std::uint32_t model =
        step.pass <= 1 && !drawn.mobys && g.model < m_opaque.size() ? m_opaque[g.model] : g.model;
    const auto* primitives = &m_models[model].primitives;

    // PVS-culled terrain draws from its compact stream, unless repaired faces are filtered in
    // place.
    if ((gpu_view.use_pvs || m_terrain_lod_active) && drawn.draw.layer == Layer::Terrain
        && !(group.repair && step.translucent)) {
        const auto& cached = drawn.prepared
                                 ? m_pvs_models[model]
                                 : prepare_terrain_indices(model, gpu_view.pvs, gpu_view.use_pvs);

        // An unprepared step counts the primitives it rejects here.
        if (!drawn.prepared) {
            drawn.pvs_primitives_rejected += cached.rejected;
        }

        // The compact stream serves only when the PVS hid some primitives.
        if (cached.rejected || cached.index_bytes) {
            primitives = &cached.primitives;
            group.compact_indices = !primitives->empty();

            // A model with every primitive hidden binds no buffer and draws nothing.
            if (group.compact_indices) {
                renderer::gpu::use_indices(cached.indices.id());
            }
        }
    }

    return primitives;
}

// Adds `p` to the group's run when `step` draws it: it extends the run when it continues it in
// material and indices; else the run is drawn and a new one starts.
void LevelScene::add_run_primitive(
    VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group, const Primitive& p
) {
    // A primitive the step does not draw is left out.
    if (!step_draws_primitive(drawn, step, group, p)) {
        return;
    }

    // Only its glowing triangles there, from the level's own index buffer (a PVS-compacted one
    // holds the whole primitives alone).
    std::uint32_t first = p.first_index;
    std::uint32_t count = p.index_count;

    // With the glow copy made at upload, only the glowing triangles are drawn.
    if (drawn.mobys && step.pass == kMobyGlow && p.glow_count != 0 && !group.compact_indices
        && (step.opaque_fragment
            || renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip))) {
        first = p.glow_first;
        count = p.glow_count;
    }

    const auto source_first = first;

    if (drawn.mobys && drawn.enhanced_materials && step.pass == kMobySolid && !group.compact_indices
        && !group.repair && p.opaque_first != 0 && !step.effects && !step.translucent
        && !step.metal) {
        first = p.opaque_first;
    }

    int short_base = -1;

    if (drawn.enhanced_materials && p.short_base >= 0 && !group.compact_indices && !group.repair
        && !step.effects && !step.metal && !step.translucent
        && (drawn.mobys ? step.pass == kMobySolid : step.pass <= 1)) {
        first = p.short_first;
        short_base = p.short_base;
    }

    // A primitive that continues the run, in material and indices, extends it.
    if (group.run_count != 0 && short_base == group.run_short_base
        && source_first == group.run_source_first + group.run_count
        && (p.material == group.run_material || (drawn.draw.state.depth_prepass && step.solid))
        && first == group.run_first + group.run_count) {
        group.run_count += count;
        return;
    }

    flush_run(drawn, step, group);
    group.run_first = first;
    group.run_source_first = source_first;
    group.run_short_base = short_base;
    group.run_count = count;
    group.run_material = p.material;
}

// Whether `step` draws `p` of the group: in the PVS, in a pass its glass, metal and cutout flags
// allow, shown by the colour pass, and with glow faces in the glow pass.
bool LevelScene::step_draws_primitive(
    VisibleLayer& drawn, const VisibleStep& step, const VisibleGroup& group, const Primitive& p
) const {
    // Repaired terrain is filtered by the PVS here, primitive by primitive.
    if (group.filter_repaired_terrain && !terrain_primitive_visible(p, drawn.draw.view.pvs)) {
        drawn.pvs_primitives_rejected += !drawn.prepared;
        return false;
    }

    const auto& material = m_materials[static_cast<std::size_t>(p.material)];

    const bool glass = drawn.enhanced_materials
                       && m_lighting->material_glass(material_model(group.g.model), p.material);
    const bool other_pass = glass ? glass_outside_step(drawn, step) : material.metal != step.metal;

    // Glass draws only in the moby metal step or the static blended pass, never in the prepass;
    // other materials draw where their metal flag says.
    if (other_pass) {
        return false;
    }

    // Materials the colour pass hides are skipped.
    if (!colour_material_visible(p, material, group.g.model, drawn.enhanced_materials)) {
        return false;
    }

    // The effect depth and blend steps partition the same alpha range. Skip ranges which
    // cannot meet the active test instead of drawing and discarding every fragment.
    if (drawn.mobys && step.effects && group.g.blend != 2
        && group.g.model < m_moby_vertex_alpha.size()) {
        const auto& resolved =
            drawn.enhanced_materials
                ? m_lighting->resolve_material(material_model(group.g.model), p.material, material)
                : material;
        const float alpha = resolved.colour[3];
        const auto vertices = m_moby_vertex_alpha[group.g.model];
        const auto tint = group.g.tint_alpha;

        if (std::isfinite(alpha) && alpha >= 0 && std::isfinite(vertices[1])
            && std::isfinite(tint[1])) {
            const bool opaque = resolved.image < 0
                                || (std::size_t(resolved.image) < m_motion_opaque_images.size()
                                    && m_motion_opaque_images[resolved.image]);
            const float maximum = vertices[1] * tint[1] * alpha;
            const float minimum = opaque ? vertices[0] * tint[0] * alpha : 0.f;
            const float reference = float(effect_reference(group.g.blend)) / 128.f;

            const bool exact_opaque =
                opaque && vertices[0] == 1.f && tint[0] == 1.f && alpha == 1.f;

            if (!effect_alpha_split_possible(
                    step.moby_step, minimum, maximum, reference, exact_opaque
                )) {
                return false;
            }
        }
    }

    // The glow pass draws a glow packet's faces only: the rest would be discarded.
    if (drawn.mobys && step.pass == kMobyGlow && !p.glow_vertices
        && (step.opaque_fragment
            || renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip))) {
        return false;
    }

    const bool is_cutout = m_materials[static_cast<std::size_t>(p.material)].cutout;

    // The cutout and blended passes draw only cutout materials, besides glass.
    if (!glass && (step.translucent || step.cutouts) && !is_cutout) {
        return false;
    }

    // An added material draws in the cutout pass alone, after every solid face it adds to.
    if (material.added > 0.0f && !step.cutouts) {
        return false;
    }

    // The solid pass draws no cutout material.
    return !(step.solid && is_cutout);
}

// Whether glass stays out of `step`: it draws only in the moby metal step or the static blended
// pass, never in the prepass.
bool LevelScene::glass_outside_step(const VisibleLayer& drawn, const VisibleStep& step) {
    // The prepass draws no glass.
    if (drawn.draw.state.depth_prepass) {
        return true;
    }

    return drawn.mobys ? step.pass != kMobyMetal : step.pass != 2;
}

// Draws the group's run, if any, with its material bound, then empties it.
void LevelScene::flush_run(VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group) {
    // An empty run has nothing to draw.
    if (group.run_count == 0) {
        return;
    }

    CpuInterval material_bindings(drawn.profile ? &drawn.breakdown.materials : nullptr);
    const auto& original = m_materials[static_cast<std::size_t>(group.run_material)];
    const bool enhanced_material = m_lighting && !drawn.draw.state.depth_prepass;

    const PreparedMaterialDraw* scenery_material =
        drawn.prepared ? prepared_run_material(drawn, group) : nullptr;
    const RunMaterial run{
        .original = original,
        .prepared = scenery_material,
        .enhanced = enhanced_material,
        .variant = run_variant(group, scenery_material, enhanced_material),
    };

    // Legacy reflection families can differ by model even without an authored catalog.
    if (enhanced_material && step.metal) {
        m_lighting->bind_material(
            *drawn.program, material_model(group.g.model), group.run_material, original
        );
    }

    // Different object types may share an original material while selecting different authored properties.
    if (!(drawn.draw.state.depth_prepass && step.solid)
        && (group.run_material != drawn.set_material || run.variant != drawn.set_variant)) {
        bind_run_material(drawn, step, group, run);
    }

    const bool glass = run_glass(step, group, run);

    // With authored materials, glass blends premultiplied and other metal by alpha.
    if (step.metal && enhanced_material) {
        // The blend changes only when the glass flag does.
        if (glass != step.premultiplied) {
            step.how.blend.source = glass ? Factor::One : Factor::SourceAlpha;
            step.premultiplied = glass;
        }
    }

    material_bindings.stop();
    // An added material (Hrugis Cloud's blue lamps): Cs x FIX + Cd, as the GS's ALPHA 0x68, over
    // the faces below at their depth, which it does not write.
    const bool added = original.added > 0.0f && !drawn.draw.state.depth_prepass;

    renderer::gpu::DrawState how = step.how;

    // The run adds its colour to the picture.
    if (added) {
        how.blend = {Factor::ConstantColour, Factor::One, Factor::Zero, Factor::One};
        how.blend_constant = {original.added, original.added, original.added, 0.0f};
        how.depth_write = false;
    }

    draw_run(drawn, step, group, how, glass);
    group.run_count = 0;
}

// The prepared bindings of the group's run material, by slot; throws when the preparation has
// none.
const PreparedMaterialDraw* LevelScene::prepared_run_material(
    const VisibleLayer& drawn, const VisibleGroup& group
) const {
    const auto first = m_prepared_draw_groups[group.gi].first_material;

    const auto materials =
        std::span(m_prepared_materials)
            .subspan(first, m_prepared_draw_groups[group.gi + 1].first_material - first);
    const auto at =
        std::ranges::lower_bound(materials, group.run_material, {}, &PreparedMaterialDraw::slot);

    // Every material a prepared group draws must have been prepared.
    if (at == materials.end() || at->slot != group.run_material) {
        throw std::runtime_error(
            std::format(
                "{} draw is missing prepared material bindings", layer_name(drawn.draw.layer)
            )
        );
    }

    return &*at;
}

// The run's material variant: the prepared one, else the lighting's when enhanced, else none.
std::uint64_t LevelScene::run_variant(
    const VisibleGroup& group, const PreparedMaterialDraw* prepared, bool enhanced
) const {
    // A prepared material holds its variant.
    if (prepared) {
        return prepared->variant;
    }

    return enhanced
               ? m_lighting->material_variant(material_model(group.g.model), group.run_material)
               : 0;
}

// The run's material: the prepared one, else the lighting's resolved one when enhanced, else the
// level's.
const Material& LevelScene::resolve_run_material(
    const VisibleGroup& group, const RunMaterial& run
) const {
    // A prepared material holds its own.
    if (run.prepared) {
        return *run.prepared->material;
    }

    return run.enhanced ? m_lighting->resolve_material(
                              material_model(group.g.model), group.run_material, run.original
                          )
                        : run.original;
}

// Whether the run is glass, in the metal step only: by its prepared bindings, else by the
// lighting's materials when enhanced.
bool LevelScene::run_glass(
    const VisibleStep& step, const VisibleGroup& group, const RunMaterial& run
) const {
    // Only the metal step draws glass.
    if (!step.metal) {
        return false;
    }

    // A prepared material holds its glass flag.
    if (run.prepared) {
        return run.prepared->glass;
    }

    return run.enhanced
           && m_lighting->material_glass(material_model(group.g.model), group.run_material);
}

// Binds the run's material: its emission, texture, cutout flag and colour, each only when it
// changes.
void LevelScene::bind_run_material(
    VisibleLayer& drawn, const VisibleStep& step, const VisibleGroup& group, const RunMaterial& run
) {
    // Count the material changes when profiling.
    if (drawn.profile) {
        ++drawn.breakdown.material_changes;
    }

    const Material& m = resolve_run_material(group, run);

    // The emission and authored material uniforms exist only with enhanced rendering.
    if (renderer::enhanced_rendering_available()) {
        bind_run_emission(drawn, step, group, run, m);
    }

    const renderer::TextureHandle texture =
        m.image >= 0 ? m_textures[static_cast<std::size_t>(m.image)] : m_white;
    // Materials share textures: rebinding one the program already samples costs driver calls for
    // nothing. A texture's clamp is its material's.
    const int wrap = (m.clamp_s ? 1 : 0) | (m.clamp_t ? 2 : 0);

    // The colour image is bound again only when it or its clamp changes.
    if (texture != drawn.set_texture || wrap != drawn.set_wrap) {
        bind_run_texture(drawn, run, m, texture);
        drawn.set_texture = texture;
        drawn.set_wrap = wrap;
    }

    // The cutout flag is set only when it changes.
    if (static_cast<int>(m.cutout) != drawn.set_cutout) {
        drawn.program->set(step.cutout, m.cutout ? 1 : 0);
        drawn.set_cutout = static_cast<int>(m.cutout);
    }

    // The material colour is set only when it changes.
    if (!drawn.colour_set || m.colour != drawn.set_colour) {
        drawn.program->set(step.colour, m.colour[0], m.colour[1], m.colour[2], m.colour[3]);
        drawn.set_colour = m.colour;
        drawn.colour_set = true;
    }

    drawn.set_material = group.run_material;
    drawn.set_variant = run.variant;
}

namespace {

// The uniforms bind_run_emission sets for each run, in the order it reads their locations.
constexpr std::array<const char*, 5> kRunEmissionUniforms = {
    "material_emission",
    "emission_vertex_colour",
    "material_diffuse_scale",
    "material_emission_contrast",
    "emission_texture",
};

}  // namespace

// The run material's authored properties and emission uniforms, and its emission image on unit 12
// when it changes.
void LevelScene::bind_run_emission(
    VisibleLayer& drawn,
    const VisibleStep& step,
    const VisibleGroup& group,
    const RunMaterial& run,
    const Material& m
) {
    const renderer::Shader& program = *drawn.program;

    // Authored materials bind their own properties; metal ones were bound above.
    if (run.enhanced && !step.metal) {
        m_lighting->bind_material(program, material_model(group.g.model), group.run_material, m);
    }

    // The matte pipeline specialisation is only useful for depth-matched opaque material draws.
    if (!run.enhanced || step.metal || !step.depth_matched) {
        program.set("ordinary_material", 0);
    }

    const auto at = program.uniforms(kRunEmissionUniforms);

    program.set(at[0], m.emission[0], m.emission[1], m.emission[2]);
    program.set(at[1], m.emission_vertex_colour ? 1 : 0);
    program.set(at[2], m.diffuse_scale);
    program.set(at[3], m.emission_contrast);
    program.set(at[4], 12);
    unsigned gpu_emission = 0;

    // A prepared material holds its emission texture; else it is looked up now.
    if (run.prepared) {
        gpu_emission = run.prepared->emission;
    } else {
        gpu_emission = drawn.draw.state.textures.gpu_texture(
            m.emission_image >= 0 ? m_textures[m.emission_image] : m_white
        );
    }

    // The emission image is bound on unit 12 only when it changes.
    if (gpu_emission != drawn.set_emission_texture) {
        renderer::gpu::use_texture(12, gpu_emission);
        drawn.set_emission_texture = gpu_emission;
    }
}

// Binds the run material's colour image `texture` and its colours on the program.
void LevelScene::bind_run_texture(
    VisibleLayer& drawn, const RunMaterial& run, const Material& m, renderer::TextureHandle texture
) {
    // Count the texture changes when profiling.
    if (drawn.profile) {
        ++drawn.breakdown.texture_changes;
    }

    // A prepared material binds the colours prepared for it; else they are looked up now.
    if (run.prepared) {
        drawn.draw.state.textures.bind_texture_colours(run.prepared->colours, *drawn.program);
    } else {
        drawn.draw.state.textures.bind_upscaled_texture_colours(
            texture, *drawn.program, drawn.draw.input.texture_filter, !m.clamp_s, !m.clamp_t
        );
    }
}

// Submits the run, its back faces first where transparent faces are sorted, then its surface
// layers, put into the target as `how` says; counts the draws.
void LevelScene::draw_run(
    VisibleLayer& drawn,
    const VisibleStep& step,
    VisibleGroup& group,
    renderer::gpu::DrawState how,
    bool glass
) {
    renderer::RenderState& state = drawn.draw.state;
    const DrawGroup& g = group.g;

    // Keep the depth-writing alpha passes intact. A depth-tested transparent shell can draw its
    // back faces before its front faces with the same blend state.
    const bool back_faces_first =
        drawn.draw.input.transparent_back_faces_first && !state.depth_prepass
        && ((step.translucent && !step.moby_step.depth_write) || glass
            || (step.effects && sorts_moby_effect_faces(step.moby_step, g.blend)));
    const bool repaired = back_faces_first && group.repair;

    const auto first_index =
        repaired ? group.run_first - group.repair->first_index : group.run_first;

    // Repaired faces are drawn from the repair's own index buffer.
    if (repaired) {
        renderer::gpu::use_indices(group.repair->buffer.id());
    }

    // Back faces draw first, with the front faces culled, then the run draws again as usual.
    if (back_faces_first) {
        how.cull = renderer::gpu::Cull::Front;
        set_draw_state(how);
        submit_run(drawn, group, first_index, group.run_count);
        how.cull = renderer::gpu::Cull::Back;
    }

    set_draw_state(how);

    submit_run(drawn, group, first_index, group.run_count, group.run_short_base);

    // The group's own index buffer is bound again after a repaired run.
    if (repaired) {
        renderer::gpu::use_indices(buffers_of(g.model).indices);
    }

    drawn.rigid_prepass_draws += group.group_rigid ? 1u : 0u;
    const unsigned draws = back_faces_first ? 2 : 1;

    state.stats.draw_calls += draws;
    state.stats.triangles += static_cast<std::uint64_t>(group.run_count / 3)
                             * static_cast<std::uint64_t>(group.instances) * draws;
    draw_run_layers(drawn, step, group);
}

// Draws a moby run's extra surface layers over the body, with their own depth test and writes;
// on Vulkan, counts the opaque runs that follow a run of the same material.
void LevelScene::draw_run_layers(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) {
    renderer::RenderState& state = drawn.draw.state;

    // Extra surfaces own their displaced depth; they cannot reuse the body's equal test.
    const int layers =
        drawn.mobys && step.pass == 0 && !state.depth_prepass && m_lighting
            ? m_lighting->surface_layers(group.g.model, group.run_source_first, group.run_count)
            : 0;

    // Count the opaque runs that follow a run of the same material, for the batching stats.
    if (drawn.profile && step.pass == kMobySolid && group.batch) {
        drawn.breakdown.opaque_same_group_neighbors +=
            layers == 0 && group.previous_bulk_material == group.run_material;
        group.previous_bulk_material = layers == 0 ? group.run_material : -1;
    }

    // A moby's extra surface layers draw over the body with their own depth test and writes.
    if (layers > 0) {
        renderer::gpu::DrawState how = step.how;

        how.depth = Compare::GreaterEqual;
        how.depth_write = true;
        set_draw_state(how);

        // Draw each surface layer in turn, after the body.
        for (int layer_index = 1; layer_index <= layers; ++layer_index) {
            m_lighting->bind_surface_layer(*drawn.program, layer_index);
            submit_run(drawn, group, group.run_source_first, group.run_count);
            ++state.stats.draw_calls;
            state.stats.triangles += static_cast<std::uint64_t>(group.run_count / 3)
                                     * static_cast<std::uint64_t>(group.instances);
        }

        m_lighting->bind_surface_layer(*drawn.program, 0);
    }
}

// Submits `count` indices from `first` for the group's instances, counted and timed when
// profiling.
void LevelScene::submit_run(
    VisibleLayer& drawn,
    const VisibleGroup& group,
    std::uint32_t first,
    std::uint32_t count,
    int short_base
) {
    // Count the draws, indirect or direct, when profiling.
    if (drawn.profile) {
        ++(group.batch ? drawn.breakdown.indirect_draws : drawn.breakdown.direct_draws);
    }

    const CpuInterval submission(drawn.profile ? &drawn.breakdown.submission : nullptr);

    submit_instances(group.batch, first, count, group.instances, short_base);
}

}  // namespace openrac::scene
