// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The steps of one layer's draw (LevelScene): the shaders, the lights and the state of each step.

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>

#include "common/stats.h"
#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/precise_depth.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/moby_passes.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"

namespace openrac::scene {

using renderer::gpu::Compare;
using renderer::gpu::Factor;
using namespace render_detail;

namespace {

using ProfileClock = std::chrono::steady_clock;

// The row of a static layer (terrain, ties, shrubs) in the tables of its pass names.
int static_layer_row(Layer layer) {
    // Terrain first.
    if (layer == Layer::Terrain) {
        return 0;
    }

    return layer == Layer::Ties ? 1 : 2;
}

// The specialised colour shader for a step: 0 for the static layers' solid pass, 2 for mobys, 1
// else.
unsigned colour_variant(bool solid, bool mobys) {
    // The solid pass has its own variant.
    if (solid) {
        return 0;
    }

    return mobys ? 2 : 1;
}

// The colour graph's name for a step of `layer`: the static layer's own, else the moby step's.
const char* colour_pass_name(Layer layer, const char* moby_pass_name) {
    // Terrain's passes are named for it.
    if (layer == Layer::Terrain) {
        return "terrain colour";
    }

    // The ties' passes are named for them.
    if (layer == Layer::Ties) {
        return "tie colour";
    }

    return layer == Layer::Shrubs ? "shrub colour" : moby_pass_name;
}

}  // namespace

// The options that choose a colour step's shader.
struct LevelScene::ColourShaderFlags {
    bool early = false;                 // Opaque colour reads the cached early lighting.
    bool batch_shader = false;          // The batched colour round's shader.
    bool specialisation_off = false;    // The unspecialised reference.
    bool fast_blended = false;          // The cheaper probe light on blended passes.
    bool static_translucent = false;    // The static blended packets' own shader.
    bool early_blended = false;         // The fringes read the early lighting.
    bool baked_probe_fallback = false;  // The baked probe fallback replaces the general shaders.
};

// Draws one layer's visible groups in their colour steps, or its depth prepass.
void LevelScene::draw_visible_layer(
    const LayerColourDraw& draw, const PreparedLayerColour* prepared_colour
) {
    const auto index = static_cast<std::size_t>(draw.layer);

    VisibleLayer drawn{
        .draw = draw,
        .prepared = prepared_colour,
        .groups = m_groups[index],
        .visible = m_colour_visible[index],
        .enhanced_materials = m_lighting && m_lighting->enhanced_materials_enabled(),
        .pvs_primitives_rejected = prepared_colour ? prepared_colour->rejected_primitives : 0,
    };

    begin_visible_layer(drawn);
    // Mobys in two passes: their solid faces, then their glow faces blended over them as the GS
    // blends them (ALPHA 0x44: (Cs - Cd) As + Cd), without writing depth.
    // Then the translucent texels of cutout materials, blended the same way, without depth.
    // Mobys: a fourth pass for those MobyProc blends (Instance::blend), then a fifth for the metal
    // packets (the shine pass), after everything else.
    // The static layers: their opaque materials without a cutout (solid), then the opaque texels
    // of the cutout ones, then those cutouts' translucent texels.
    drawn.mobys = draw.layer == Layer::Mobys;
    drawn.profile = !draw.state.depth_prepass && profiles_moby_colour(draw.layer);
    // The mobys' glow pass runs twice (polaris/features/scene/moby_passes.h): its texels at or above the GS's alpha
    // reference first, writing depth, then the rest without.
    const auto moby_steps = moby_colour_steps(draw.input.opaque_effects);
    const int steps = drawn.mobys ? static_cast<int>(moby_steps.size()) : 3;

    // Draw the layer's steps in order: the moby steps for mobys, else the solid, cutout and blended
    // passes.
    for (int step = 0; step < steps; ++step) {
        VisibleStep visible_step;

        visible_step.moby_step =
            drawn.mobys ? moby_steps[static_cast<std::size_t>(step)] : MobyPassStep{};
        visible_step.pass = drawn.mobys ? visible_step.moby_step.pass : step;
        visible_step.pass_bit = 1u << step;
        const StepStart start = start_visible_step(drawn, visible_step);

        // The depth prepass stops at its first step that is not opaque.
        if (start == StepStart::Stop) {
            break;
        }

        // A step this round leaves out is skipped.
        if (start == StepStart::Skip) {
            continue;
        }

        run_visible_step(drawn, visible_step);
    }

    finish_visible_layer(drawn);
}

// Turns on the layer's clip planes, depth range and textures, for its steps.
void LevelScene::begin_visible_layer(VisibleLayer& drawn) const {
    const Layer layer = drawn.draw.layer;
    const renderer::FrameInput& input = drawn.draw.input;

    // Precise depth (polaris/core/precise_depth.h): the world's draws send clip-space z to the window as
    // it is, with the camera's projection in that form, so the same depth lands there with 32-bit
    // float precision; everything else keeps OpenGL's form.
    drawn.precise = renderer::precise_depth();

    // Precise depth maps clip-space z from 0 to 1, as the projection expects.
    if (drawn.precise) {
        renderer::gpu::set_precise_depth(true);
    }

    drawn.drawn_clip = renderer::multiply(
        drawn.precise ? renderer::zero_to_one(input.camera.projection) : input.camera.projection,
        input.camera.view
    );
    // The joint palettes (live mobys): unit 1; the textures go on unit 0.
    drawn.palettes = layer == Layer::Mobys && m_palette.id() != 0;
    renderer::gpu::use_texture(kLightUnit, m_lights.id());

    // The joint palette is bound for live mobys and for the batched colour round.
    if (drawn.palettes || drawn.draw.colour_batch) {
        renderer::gpu::use_texture(kPaletteUnit, m_palette.id());
    }
}

// The frame's uniforms, on the program the next passes draw with: the solid one for the static
// layers' opaque materials without a cutout (mesh.frag, OPENRAC_SOLID), the general one else.
void LevelScene::use_visible_shader(
    const VisibleLayer& drawn, const renderer::Shader& shader, bool depth_matched, bool prepared
) {
    const renderer::RenderState& state = drawn.draw.state;

    shader.use();
    shader.set("view_projection", drawn.drawn_clip);
    bind_terrain_morph(shader, drawn.draw.layer);
    shader.set("clip_zero_to_one", drawn.precise ? 1 : 0);
    shader.set("picture_scale", state.target.picture_scale_x);

    // The depth prepass needs only the transform, skinning and texture units; it shades nothing.
    if (state.depth_prepass) {
        bind_prepass_uniforms(drawn, shader);
        return;
    }

    bind_ambient_visibility(state, shader);
    bind_visible_lights(drawn, shader);
    bind_visible_lighting(drawn, shader, depth_matched);

    // An unprepared pass declares its shader reads here.
    if (!prepared) {
        const auto reads = renderer::graphics_shader_reads("world colour inputs");

        // A pass whose reads cannot be declared cannot draw.
        if (!reads) {
            throw std::runtime_error(reads.error().message);
        }
    }
}

// The depth prepass's uniforms: the view, skinning and texture units.
void LevelScene::bind_prepass_uniforms(const VisibleLayer& drawn, const renderer::Shader& shader) {
    shader.set("view", drawn.draw.input.camera.view);
    shader.set("skinning", drawn.palettes ? 1 : 0);
    shader.set("palette_texture", static_cast<int>(kPaletteUnit));
    shader.set("light_texture", static_cast<int>(kLightUnit));
    shader.set("tex_T0", 0);
}

// The ambient visibility (GTAO) uniforms, and its texture on unit 11 when there is one.
void LevelScene::bind_ambient_visibility(
    const renderer::RenderState& state, const renderer::Shader& shader
) {
    shader.set("gtao_enabled", state.surface_lighting.ambient_visibility != 0 ? 1 : 0);
    shader.set("gtao_visibility", 11);

    // The ambient visibility texture is bound on unit 11 when there is one.
    if (state.surface_lighting.ambient_visibility != 0) {
        renderer::gpu::use_texture(11, state.surface_lighting.ambient_visibility);
    }
}

// The shader's point_lit mode for a layer (mesh.vert): the rules' own number for terrain; 3 for
// the ties and shrubs of a game whose LightTies and LightShrubs merge a third light from them
// (Going Commando's are lit again on the CPU instead, tie_relight.h); 0 for anything else.
int LevelScene::world_point_lit(Layer layer) const {
    // Terrain takes the lights by its game's rule.
    if (layer == Layer::Terrain) {
        return static_cast<int>(m_point_light_rules);
    }

    const bool scenery = layer == Layer::Ties || layer == Layer::Shrubs;

    return scenery && m_point_light_rules == PointLightRules::ByReach ? 3 : 0;
}

// The lighting switch, skinning, light sets and point lights' uniforms.
void LevelScene::bind_visible_lights(const VisibleLayer& drawn, const renderer::Shader& shader) {
    const Layer layer = drawn.draw.layer;

    // The terrain's vertex colours are the game's own lighting (the extractor lights it as
    // LightTfrags does): it gets no viewer sun.
    shader.set("lighting", lighting && layer != Layer::Terrain ? 1 : 0);
    shader.set("skinning", drawn.palettes ? 1 : 0);
    shader.set("palette_texture", static_cast<int>(kPaletteUnit));
    shader.set("light_texture", static_cast<int>(kLightUnit));
    bind_light_sets(shader);
    std::array<float, 32> point_positions{};
    std::array<float, 32> point_colours{};

    // Split the eight point lights, each a colour then a position, into the shader's two arrays.
    for (std::size_t i = 0; i < 8; ++i) {
        std::copy_n(m_point_lights.data() + i * 8, 4, point_colours.data() + i * 4);
        std::copy_n(m_point_lights.data() + i * 8 + 4, 4, point_positions.data() + i * 4);
    }

    shader.set("probe_point_position", point_positions);
    shader.set("probe_point_colour", point_colours);
    const int point_lit = world_point_lit(layer);

    shader.set("point_lit", point_lit);

    // A layer lit by point lights gets the lights' full table.
    if (point_lit != 0) {
        shader.set("world_point_lights", m_point_lights);
    }

    // Mobys get their point lights, two vectors each, when any are near.
    if (!m_moby_point_lights.empty()) {
        shader.set("moby_point_lights", std::span<const std::array<float, 8>>(m_moby_point_lights));
    }
}

// The registered lighting's, the shadows', the fog's and the passes' uniforms.
void LevelScene::bind_visible_lighting(
    const VisibleLayer& drawn, const renderer::Shader& shader, bool depth_matched
) {
    const renderer::FrameInput& input = drawn.draw.input;

    // The registered lighting's uniforms; without it the shader keeps the game's lighting.
    if (m_lighting) {
        m_lighting->bind(
            shader, drawn.draw.layer, m_hero_enabled || m_sun_enabled, &input.camera, depth_matched
        );
    }

    // The registered lighting's wetness too.
    if (m_lighting) {
        m_lighting->bind_wetness(shader);
    }

    bind_sun_shadow(shader, input.camera, input.shadow_filter);
    bind_cloud_shadows(shader, input, drawn.draw.world_view);

    // The early lighting's result, where registered lighting drew one.
    if (m_lighting) {
        m_lighting->bind_early(shader, input, drawn.draw.state);
    }

    bind_hero_shadow(shader);
    const auto fog = visible_fog();

    shader.set("fog_colour", fog.colour);
    shader.set("fog_params", fog.params);
    shader.set("view", input.camera.view);
    shader.set("effect_pass", 0);
    shader.set("metal_pass", 0);

    // Bind deformation descriptors before capture; every group restores its own enable flag before
    // drawing.
    if (m_lighting) {
        m_lighting->bind_deformation(shader, false);
    }
}

// Sets up `step` from its pass: Skip when this round leaves it out, Stop when the depth prepass
// reaches a step that is not opaque.
LevelScene::StepStart LevelScene::start_visible_step(
    const VisibleLayer& drawn, VisibleStep& step
) const {
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;

    step.effects = mobys && pass == kMobyEffects;

    // A prepared step that no group draws is skipped.
    if (drawn.prepared && !(drawn.prepared->passes & step.pass_bit)) {
        return StepStart::Skip;
    }

    step.opaque_fragment = step.moby_step.opacity_split > 0;
    const bool opaque = mobys ? pass == 0 || step.opaque_fragment : pass <= 1;

    // The depth prepass draws only opaque steps, which come first, so it stops at the first other.
    if (state.depth_prepass && !opaque) {
        return StepStart::Stop;
    }

    // A step outside this round of the batched colour is skipped.
    if (!runs_colour_step(
            drawn.draw.colour_batch, state.opaque_colour_phase, opaque, !mobys && pass == 0
        )) {
        return StepStart::Skip;
    }

    step.solid = !mobys && pass == 0;
    step.sweep_translucent = !state.depth_prepass && pass == 2;

    // The sweep's experiment that leaves the static blended pass out.
    if (step.sweep_translucent && m_sweep_translucent_off) {
        return StepStart::Skip;
    }

    // The sweep's other experiment: the mobys' late glow, blended and metal draws.
    if (m_sweep_moby_blended_off && mobys && !state.depth_prepass && !opaque
        && pass != kMobyTranslucent) {
        return StepStart::Skip;
    }

    return StepStart::Draw;
}

// Draws one step of the layer: its timing, program and state, then its groups, recorded through
// the colour graph when prepared.
void LevelScene::run_visible_step(VisibleLayer& drawn, VisibleStep& step) {
    time_visible_step(drawn, step);
    const renderer::Shader* selected = select_step_shader(drawn, step);
    CpuInterval shader_setup(drawn.profile ? &drawn.breakdown.shader : nullptr);

    bind_step_program(drawn, step, *selected);
    set_step_state(drawn, step);
    shader_setup.stop();

    // A prepared step records through the colour graph with its declared inputs; else it draws
    // now.
    if (drawn.prepared) {
        record_visible_step(drawn, step);
    } else {
        draw_step_groups(drawn, step);
    }
}

// Names and starts the step's GPU timing: each static layer's passes in the late round, the moby
// steps in the late round, and the mobys' glow and effect steps always.
void LevelScene::time_visible_step(const VisibleLayer& drawn, VisibleStep& step) {
    const Layer layer = drawn.draw.layer;
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;

    step.reused =
        state.reuse_prepass_depth && !state.depth_prepass && (mobys ? pass == 0 : pass <= 1);

    // Each static layer's passes are timed on the GPU under their own names in the late round.
    if ((layer == Layer::Terrain || layer == Layer::Ties || layer == Layer::Shrubs)
        && !state.depth_prepass && state.opaque_colour_phase < 0) {
        static constexpr const char* kNames[][3] = {
            {"terrain solid", "terrain cutout", "terrain translucent"},
            {"ties solid", "ties cutout", "ties translucent"},
            {"shrubs solid", "shrubs cutout", "shrubs translucent"},
        };

        step.layer_pass.emplace(
            kNames[static_layer_row(layer)][pass], stats::kGpu, std::source_location::current()
        );
    }

    static constexpr const char* kMobyPassNames[] =
        {"mobys opaque", "mobys glow", "mobys translucent", "mobys effects", "mobys metal"};
    step.moby_pass_name = mobys ? kMobyPassNames[pass] : "";

    // The glow, effect and translucent steps are named for whether they write depth.
    if (mobys && pass == kMobyGlow) {
        step.moby_pass_name = step.moby_step.depth_write ? "mobys glow depth" : "mobys glow blend";
    } else if (step.effects) {
        step.moby_pass_name =
            step.moby_step.depth_write ? "mobys effects depth" : "mobys effects blend";
    } else if (mobys && pass == kMobyTranslucent) {
        step.moby_pass_name =
            step.moby_step.depth_write ? "mobys translucent depth" : "mobys translucent blend";
    }

    // Moby steps are timed on their own in the late round, and the glow and effect steps always.
    if (mobys && !state.depth_prepass
        && (state.opaque_colour_phase < 0 || pass == kMobyGlow || step.effects)) {
        step.layer_pass.emplace(step.moby_pass_name, stats::kGpu, std::source_location::current());
    }
}

// The program `step` draws with: the colour shader its pass and options choose, or the rigid
// depth program for the static groups' prepass.
const renderer::Shader* LevelScene::select_step_shader(
    const VisibleLayer& drawn, VisibleStep& step
) const {
    const renderer::RenderState& state = drawn.draw.state;
    const renderer::Shader* selected = choose_colour_shader(drawn, step);

    step.depth_reference = selected;
    step.rigid = state.target.normal_texture ? &m_rigid_surface_depth[step.solid]
                                             : &m_rigid_depth[step.solid];
    step.rigid_prepass = state.depth_prepass && renderer::enhanced_rendering_available()
                         && !drawn.mobys && step.rigid->id()
                         && renderer::render_opt::enabled(renderer::render_opt::Opt::PrepassRigid);

    // Static groups draw their prepass with the rigid program, unless they float on water.
    if (step.rigid_prepass && !drawn.groups.empty() && !drawn.groups.front().floats_on_water) {
        selected = step.rigid;
    }

    return selected;
}

// The colour shader `step` draws with, from the frame's options; the baked probe fallback
// replaces the general and solid shaders with its own.
const renderer::Shader* LevelScene::choose_colour_shader(
    const VisibleLayer& drawn, VisibleStep& step
) const {
    const renderer::FrameInput& input = drawn.draw.input;
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;
    ColourShaderFlags flags;

    // Chrome overlays reuse the same cached GI so they preserve gameplay edge reflections.
    flags.early = !state.depth_prepass
                  && (mobys ? pass == kMobySolid || pass == kMobyMetal : pass <= 1) && m_lighting
                  && m_lighting->early_matches(input, state);
    flags.batch_shader =
        drawn.draw.colour_batch && state.opaque_colour_phase >= 0 && !step.opaque_fragment;
    static const bool& specialisation_off = stats::probe(
        "OPENRAC_OPAQUE_SPECIALISE_OFF", "Reference: unspecialised mesh colour shaders"
    );
    flags.specialisation_off = specialisation_off;
    static const bool& fast_off = stats::probe(
        "OPENRAC_PROBE_FAST_OFF", "Reference: full probe light on blended static passes"
    );
    // The cheaper probe light is selected within the static blended variants.
    flags.fast_blended =
        !fast_off && !m_sweep_translucent_full
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ProbeFastBlended);
    flags.static_translucent = !state.depth_prepass && !mobys && pass == 2
                               && m_static_translucent.id() && !specialisation_off;
    flags.early_blended =
        flags.static_translucent && !m_sweep_translucent_full && m_static_translucent_early.id()
        && renderer::render_opt::enabled(renderer::render_opt::Opt::BlendedEarlyLight) && m_lighting
        && m_lighting->early_matches(input, state);
    step.force_probe_fallback = step.sweep_translucent && m_sweep_translucent_unlit;
    flags.baked_probe_fallback =
        !state.depth_prepass && m_probe_fallback.id() && m_lighting
        && (step.force_probe_fallback
            || m_lighting->probe_mode_for_layer(drawn.draw.layer, m_hero_enabled || m_sun_enabled)
                   == 0);
    const renderer::Shader* selected = pick_colour_shader(drawn, step, flags);

    // The baked probe fallback replaces the general and solid shaders with its own.
    if (flags.baked_probe_fallback) {
        // Each shader with a fallback is swapped for it.
        if (selected == &m_mesh) {
            selected = &m_probe_fallback;
        } else if (selected == &m_solid) {
            selected = &m_probe_fallback_solid;
        }
    }

    static const bool& game_light_off = stats::probe(
        "OPENRAC_GAME_LIGHT_SHADERS_OFF",
        "Reference: the full mesh shaders where only the game's own light is drawn"
    );

    // Only the game's own light in this frame: the forms without the code it never runs.
    if (flags.baked_probe_fallback && !step.force_probe_fallback && !game_light_off
        && m_lighting->game_light_only()) {
        selected = game_light_shader(selected);
    }

    return selected;
}

// The colour shader `flags` pick for `step`, before the baked probe fallback.
const renderer::Shader* LevelScene::pick_colour_shader(
    const VisibleLayer& drawn, const VisibleStep& step, const ColourShaderFlags& flags
) const {
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const bool solid = step.solid;
    const int pass = step.pass;
    const auto& specialised = flags.early ? m_early_colour_specialised : m_colour_specialised;
    const unsigned variant = colour_variant(solid, mobys);

    // Both depth variants retain identical positions and alpha coverage.
    if (state.depth_prepass) {
        return depth_shader(state, solid);
    }

    // The coverage view: the same alpha handling, with the coverage colours.
    if (m_lighting && m_lighting->coverage_view() && m_coverage.id()) {
        // The baked probe fallback keeps the general shaders, which it then replaces.
        if (flags.baked_probe_fallback) {
            return solid ? &m_solid : &m_mesh;
        }

        return solid ? &m_coverage_solid : &m_coverage;
    }

    // The mobys' blended passes read the cheaper probe light too (Enhanced, lossy).
    if (mobys && flags.fast_blended && m_mesh_fast.id()
        && (pass == kMobyGlow || pass == kMobyTranslucent || pass == kMobyEffects)) {
        return &m_mesh_fast;
    }

    // Low effects detail: the fringes read the early lighting of the surfaces they lie on.
    if (flags.static_translucent && flags.early_blended) {
        return &m_static_translucent_early;
    }

    // Static blended packets omit moby-only vertex work.
    if (flags.static_translucent) {
        return flags.fast_blended ? &m_static_translucent : &m_static_translucent_full;
    }

    // Opaque variants specialise alpha handling for each geometry kind.
    if (!flags.specialisation_off && specialised[variant].id()
        && (flags.batch_shader || (mobys ? pass == 0 : pass <= 1))) {
        return &specialised[variant];
    }

    // The reference batch draws solid static geometry with the solid shader, which has no
    // discard. A shader that can discard is depth tested after it runs, and on MoltenVK its solid
    // draws over the reused EQUAL depth came out unlike the solid shader's.
    if (flags.batch_shader && solid) {
        return flags.early ? &m_early_solid : &m_solid;
    }

    // The reference batch keeps dynamic alpha handling.
    if (flags.batch_shader) {
        return flags.early ? &m_early_colour_opaque : &m_colour_opaque;
    }

    // Opaque colour consumes the cached compute lighting; blended surfaces and unsupported early
    // passes retain fragment lighting.
    return colour_or_early_shader(flags.early, solid);
}

// The depth prepass's shader: with smooth normals when early lighting and AO request them.
const renderer::Shader* LevelScene::depth_shader(
    const renderer::RenderState& state, bool solid
) const {
    // Early lighting and AO request smooth normals alongside depth.
    if (state.target.normal_texture != 0) {
        return solid ? &m_surface_depth_solid : &m_surface_depth;
    }

    return solid ? &m_depth_solid : &m_depth;
}

// The opaque colour shader reading the early lighting, else the one lighting each fragment.
const renderer::Shader* LevelScene::colour_or_early_shader(bool early, bool solid) const {
    // Opaque colour consumes the cached compute lighting.
    if (early) {
        return solid ? &m_early_solid : &m_early_mesh;
    }

    return solid ? &m_solid : &m_mesh;
}

// Binds `wanted` when the program differs, or was set up for another pass, and forgets the
// material state; then turns the probe and both shadows off when the step forces the fallback.
void LevelScene::bind_step_program(
    VisibleLayer& drawn, VisibleStep& step, const renderer::Shader& wanted
) {
    const bool prepared = drawn.prepared != nullptr;

    step.depth_matched = drawn.mobys ? step.pass == 0 : step.pass <= 1;

    // A different shader, or the same one set up for another pass, binds again and forgets the
    // material state.
    if (drawn.program != &wanted || drawn.program_depth_matched != step.depth_matched
        || drawn.program_prepared != prepared) {
        use_visible_shader(drawn, wanted, step.depth_matched, prepared);

        // Count the binds when profiling.
        if (drawn.profile) {
            ++drawn.breakdown.shader_binds;
        }

        drawn.program = &wanted;
        drawn.program_depth_matched = step.depth_matched;
        drawn.program_prepared = prepared;
        drawn.forget_material();
    }

    // Forcing the probe fallback turns the probe and both shadows off.
    if (step.force_probe_fallback) {
        wanted.set(drawn.program->uniform("probe_mode"), 0);
        wanted.set(drawn.program->uniform("sun_shadow_enabled"), 0);
        wanted.set(drawn.program->uniform("hero_shadow_enabled"), 0);
    }
}

// The step's depth test, blending and pass uniforms on the bound program.
void LevelScene::set_step_state(const VisibleLayer& drawn, VisibleStep& step) const {
    const renderer::Shader& program = *drawn.program;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;

    step.cutout = program.uniform("cutout");
    step.colour = program.uniform("material_colour");
    // The cutout materials' opaque texels (static layers).
    step.cutouts = !mobys && pass == 1;
    // The blended mobys' pass: their whole models, all texels, at their alpha (blend 1, and 3
    // fading at the draw distance: ALPHA 0x44, (Cs - Cd) As + Cd) or added (blend 2: 0x48,
    // Cs As + Cd), depth tested, as ReRAC draws MobyProc's translucent, fading and additive
    // groups: the texels at or above the moby's alpha reference write depth, the rest not.
    // The metal packets: blended over the moby with ALPHA 0x44, depth tested and not written,
    // pulled a little toward the camera (MobyProc adds 1000 to their GS Z; mesh.vert).
    step.metal = mobys && pass == 4;
    step.translucent = pass == 2;
    // Over the reused prepass depth, GEQUAL passes exactly the fragments EQUAL does: every
    // surface drawn here is in the prepass, so none is nearer than the depth it left. Adreno
    // turns its low-resolution Z (LRZ) off for EQUAL, and keeps it for GEQUAL without writes.
    // The editor's materials are double-sided: nothing is culled.
    const auto reused = renderer::render_opt::enabled(renderer::render_opt::Opt::OpaqueDepthGequal)
                            ? Compare::GreaterEqual
                            : Compare::Equal;
    step.how = {
        .depth = step.reused ? reused : Compare::GreaterEqual,
        .depth_write = !step.reused,
    };
    program.set("metal_pass", step.metal ? 1 : 0);
    program.set("glow_pass", mobys && pass == 1 ? 1 : 0);
    program.set("translucent_pass", step.translucent ? 1 : 0);
    program.set("effect_pass", step.effects ? 1 : 0);

    // Every moby step after the opaque one blends, as do the static layers' blended passes.
    if (mobys ? pass >= 1 : pass >= 2) {
        step.how.blend = renderer::gpu::kOver;
        step.how.depth_write = mobys && step.moby_step.depth_write;
    }

    step.premultiplied = false;
    program.set("gameplay_rim_lift", m_gameplay_rim_lift[0], m_gameplay_rim_lift[1]);
    program.set("glow_split", step.moby_step.glow_split);
    program.set("opacity_split", step.moby_step.opacity_split);

    // An opaque fragment step writes colour without blending.
    if (step.opaque_fragment) {
        // Preserve destination alpha like the original moby blend, while replacing RGB.
        step.how.blend.source = Factor::One;
        step.how.blend.target = Factor::Zero;
    }

    program.set("gameplay_rim_parameters", m_gameplay_rim[0], m_gameplay_rim[1]);
}

// Records a prepared step through the colour graph with its declared inputs.
void LevelScene::record_visible_step(VisibleLayer& drawn, VisibleStep& step) {
    const renderer::RasterInputs& inputs = step_colour_inputs(*drawn.prepared, step);

    const auto draw_groups = [&] {
        draw_step_groups(drawn, step);
    };
    const auto timed_record = [&] {
        const stats::Scope timing("mobys colour recording");
        draw_groups();
    };
    std::function<void()> record = std::cref(draw_groups);
    std::optional<stats::Scope> timing;

    // When profiling, the recording is timed as a stats scope of its own.
    if (drawn.profile) {
        record = std::cref(timed_record);
        timing.emplace("mobys colour graph and recording");
    }

    const auto recorded = renderer::colour_pass(
        colour_pass_name(drawn.draw.layer, step.moby_pass_name),
        drawn.draw.state.target,
        record,
        // Authored moby surface layers can write their own displaced depth.
        renderer::colour_with_depth(
            true,
            drawn.mobys ? step.pass == kMobySolid || step.moby_step.depth_write
                        : !step.reused && !step.translucent
        ),
        {.geometry = inputs.geometry,
         .raster_textures = inputs.textures,
         .bound_shader_reads = true}
    );

    // A failed recording stops the frame with its message.
    if (!recorded) {
        throw std::runtime_error(recorded.error().message);
    }
}

// The inputs a prepared step declares: the overlay's for the metal step, the effects' for the
// effect step, else the main passes'.
const renderer::RasterInputs& LevelScene::step_colour_inputs(
    const PreparedLayerColour& prepared, const VisibleStep& step
) {
    // The metal step reads the overlay's inputs.
    if (step.metal) {
        return prepared.overlay_inputs;
    }

    return step.effects ? prepared.effect_inputs : prepared.inputs;
}

// Restores what the layer changed, and publishes its profile and gauges.
void LevelScene::finish_visible_layer(VisibleLayer& drawn) const {
    // The moby colour breakdown goes to the stats when profiling.
    if (drawn.profile) {
        drawn.breakdown.publish(drawn.draw.state.opaque_colour_phase);
    }

    // The layer's culling and prepass counts go to the stats overlay when it is on.
    if (stats::enabled()) {
        publish_visible_gauges(drawn);
    }

    // Restore the usual clip-space depth range.
    if (drawn.precise) {
        renderer::gpu::set_precise_depth(false);
    }

    // Unbind the joint palette, unless the batched colour round still reads it.
    if (drawn.palettes && !drawn.draw.colour_batch) {
        renderer::gpu::use_texture(kPaletteUnit, 0);
    }
}

// The layer's culling and prepass counts, as stats gauges.
void LevelScene::publish_visible_gauges(const VisibleLayer& drawn) {
    const auto& names = layer_gauge_names(drawn.draw.layer);

    // The rigid prepass counts mean something only in the depth prepass.
    if (drawn.draw.state.depth_prepass) {
        stats::gauge(names.rigid_draws, double(drawn.rigid_prepass_draws));
        stats::gauge(names.empty_groups, double(drawn.empty_prepass_groups));
    }

    stats::gauge(names.pvs_instances, static_cast<double>(drawn.draw.pvs_rejected));
    stats::gauge(names.pvs_primitives, static_cast<double>(drawn.pvs_primitives_rejected));
    stats::gauge("pvs enabled", drawn.draw.pvs_enabled ? 1 : 0);
}

}  // namespace openrac::scene
