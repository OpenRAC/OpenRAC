// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The viewer's renderers: a loaded level on the GPU, drawn through the port's
// renderer (renderer/renderer.h) as one BucketRenderer per layer, in the
// game's order: the sky shells, then terrain, ties, shrubs and mobys.
//
// Every mesh shares one vertex and one index buffer; the instances of a class
// are drawn with one instanced call per material, their matrices in an
// instance buffer. Live mobys are skinned in the vertex shader with the joint
// palettes the game's animation fields give (moby_pose.h), from a float
// texture each instance indexes. Textures go through the renderer's texture pool. The
// conventions are the game's: Z up, reversed depth (cleared to 0, GEQUAL).
// Lighting is a fixed sun and ambient, only so shapes read: the game's own
// lights (tie and shrub light indices, the level's directional lights) are
// not applied yet.

#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "renderer/debug/debug_lines.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gpu_draw.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/fog.h"
#include "renderer/world/gpu.h"
#include "scene/level.h"
#include "scene/level_lighting.h"
#include "scene/motion.h"
#include "scene/point_light_rules.h"
#include "scene/shader_slots.h"
#include "scene/shadow_atlas.h"
#include "scene/shadow_draws.h"
#include "scene/shadow_scroll.h"
#include "scene/shadow_transition.h"
#include "scene/shrub_draw.h"
#include "scene/sun_shadow.h"

namespace openrac::scene {

struct MobyPassStep;

// The ties and shrubs as the game holds them this tick (GameProfile::scenery_matrices), one per
// instance as loaded in each layer's order: the matrices' first three columns and translation; and
// per tie its bounding sphere and the point lights its record lists (+0x1A, four nibbles, 0xF
// ends). Empty: drawn as loaded.
struct GameScenery {
    // The ties' (0) and the shrubs' (1) matrices, each tie's bounding sphere and light list.
    std::array<std::vector<std::array<float, 12>>, 2> matrices;
    std::vector<std::array<float, 4>> tie_spheres;
    std::vector<std::uint16_t> tie_lights;
    // The same of the shrubs (their records' +0 and +0x1E).
    std::vector<std::array<float, 4>> shrub_spheres;
    std::vector<std::uint16_t> shrub_lights;
    // Per tie and per shrub, nonzero where the game has hidden it in its record: a tie's +0x1E bit
    // 2, a shrub's +0x16 bit 0, which Going Commando's TieProc (0x2F133C) and ShrubProc
    // (0x2E15B0) test to leave it undrawn. Empty: none hidden.
    // The frontend also applies the scaled draw-distance limits.
    // Camera PVS and near-plane culls leave shadow casters resident; the visible pass applies them.
    std::vector<std::uint8_t> tie_hidden;
    std::vector<std::uint8_t> shrub_hidden;
    // Each terrain fragment's occlusion word, in the game's fragment order (its tfrag records'
    // +0x3B byte and +0x3A bit), for a game whose frame mask stands in for a baked grid
    // (LevelScene::set_game_pvs). Empty: the words as loaded.
    std::vector<std::uint16_t> terrain_occlusion;
    // Each terrain fragment's bounding sphere, in the same order, in world units.
    std::vector<std::array<float, 4>> terrain_spheres;
    // Per terrain fragment, nonzero where it is past the terrain's far cull this tick (the
    // level's, 960 units, times Draw distance). Empty: none.
    std::vector<std::uint8_t> terrain_far;
    // The ties a mod hides (openrac_api.tie_hide), sorted: for every game, with or without the
    // records above.
    std::vector<int> mod_hidden_ties;
    // Per tie (0) and per shrub (1), TieProc's and ShrubProc's wind lean this tick
    // (GameProfile::scenery_sway): x and y move by these times the height above the instance's
    // origin. Empty: none of the layer sways.
    std::array<std::vector<std::array<float, 2>>, 2> sway;
};

// Which of the sky's shells a sky pass draws. The game draws its sky's sprites (stars, glows)
// between two of the shells: the shells drawn before them lie under the sprites, the others over
// them (FrameInput::sky_shells_under_sprites).
enum class SkyShells : std::uint8_t {
    All,           // every shell, then the fog overlay
    UnderSprites,  // the shells the game drew before the sprites
    OverSprites,   // the other shells, then the fog overlay
};

// A loaded level on the GPU and what draws it: its models, instances, materials, shadows and
// the registered lighting hook, drawn one layer at a time.
//
// Made, drawn and released on the thread that holds the graphics context.
class LevelScene {
public:
    // Supplies optional visual deformation to external velocity passes without owning the provider.
    std::string deformation_vertex(std::string source) const;
    // Optional surface-layer alpha coverage for the object's velocity pass.
    std::string motion_fragment(std::string source) const;
    // Reports actual resource-backed deformation, not merely a model's eligibility.
    bool deformation_active() const;
    // Authored anchors of water attachments, shared by every deformation pass.
    void floating_anchors(std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors) const;

    // Takes `level`'s PCSX2 pack pictures for the next upload(), so that each one leaves memory as
    // soon as the GPU has it: the level itself no longer holds them.
    void take_pictures(LevelData& level);
    // Upload a level; the GL context must be current.
    bool upload(const LevelData& level, renderer::TexturePool& textures, std::string& error);
    // Frees the level's GL objects; the context must be current. The textures go with
    // release_textures.
    void release();
    // Frees the level's textures in `textures`, the pool upload() made them in. The pool outlives
    // the level, so without this each level load would keep every texture of the last one.
    void release_textures(renderer::TexturePool& textures);

    // Models loaded into `level` (load_model) after upload, drawn without uploading the level
    // again. Call from the thread that owns the graphics, with no frame in flight: it extends
    // what a render job reads (the models, the materials, the textures).
    //
    // The index of a model is the same in the level and in the scene, so that an Instance and the
    // level's own data (the models' bounds, the picker) agree. The scene keeps copies of some of
    // the level's models after them (upload's material-order copies), so a model loaded later
    // would be given an index the scene has in use: align_models first pads `level.models` with
    // empty models up to the scene's count, and the next load_model then gets the index the scene
    // will give it. Models the level was read with before upload need none of this.
    std::size_t model_count() const { return m_models.size(); }

    // Pads `level.models` with empty models up to model_count(), as the comment above says.
    void align_models(LevelData& level) const;
    // Adds what `level` gained since upload, or since the last call: its models after the aligned
    // ones, the materials and images they came with. A model is drawn as a moby is (the live layer,
    // Instance::model) and nowhere else (not in the static layers, not in a level's own tables).
    // The vertices and indices of one call go into buffers of their own (a chunk), so the level's
    // buffers are not touched, and the cost is that of the new meshes, not of the level. False,
    // with `error`, when the level is not the one uploaded or the models were not aligned.
    bool add_loaded_models(
        const LevelData& level, renderer::TexturePool& textures, std::string& error
    );
    // Uploads, per model drawn see-through, its triangles with their winding repaired
    // (mesh_winding.h), at the rendered primitives' offsets. After the groups are built.
    void prepare_transparent_winding(const LevelData& level);

    // Draws `layer` of the frame into the bound target. `pass_name`, when given, names its pass
    // (else the layer's name) and gives it a colour pass of its own. `world_view` false leaves out
    // what only the world camera's view takes (cloud shadows, for one).
    void draw_layer(
        Layer layer,
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        std::string_view pass_name = {},
        bool world_view = true
    );
    // Draws the sky's `shells` of the frame into the bound target, as draw_layer draws all of
    // them for the sky layer.
    void draw_sky(
        const renderer::FrameInput& input, renderer::RenderState& state, SkyShells shells
    );
    // The mod-only animated scenery layer at this presentation time (seconds since startup).
    std::vector<Instance> animated_instances(double seconds) const;
    // Returns whether this frame draws the early lighting: the hook has probe data and supports it,
    // and the probes or a per-pixel sun or hero shadow are on.
    bool needs_early_lighting(const renderer::FrameInput& input) const;

    // Registers the level's probe and early lighting (scene/level_lighting.h), replacing what it
    // had; without one the scene lights as the game does. Before upload.
    void set_level_lighting(std::unique_ptr<LevelLighting> provider) {
        m_lighting = std::move(provider);
    }

    // The registered lighting, or null.
    LevelLighting* level_lighting() const { return m_lighting.get(); }

    // Returns whether a lighting hook is registered and has probe data uploaded.
    bool probe_data_available() const { return m_lighting && m_lighting->has_data(); }

    // Draws the early lighting from the frame's surface inputs into `state`, preparing the shadows
    // first unless the sky already did. A failure is logged and the frame goes on without it.
    void render_early_lighting(
        const renderer::SurfaceLightingInputs& surface,
        const renderer::FrameInput& input,
        renderer::RenderState& state
    );
    // Turns the hero's shadow on or off. False, with `error`, when it is asked for without Vulkan,
    // an enhanced build and probe data.
    bool enable_hero_shadow(bool enabled, std::string& error);

    // Returns whether the hero's shadow is on.
    bool hero_shadow_enabled() const { return m_hero_enabled; }

    // Turns the sun's shadows on or off, as enable_hero_shadow does the hero's.
    bool enable_sun_shadow(bool enabled, std::string& error);

    // Returns whether the shadows share one atlas rather than a map each.
    bool shadow_atlas_active() const { return m_shadow_atlas_active; }

    // Returns whether the opaque colour of all layers is drawn as one GPU-driven batch (Vulkan).
    bool batches_opaque_colour() const;
    // Returns whether `layer` draws blended texels after its opaque ones, so its colour pass needs
    // a barrier between them.
    bool colour_blend_barrier(Layer layer) const;
    // Borrows view-matched lighting buffers owned by the registered provider through this frame.
    std::span<const unsigned> opaque_colour_buffers(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const;

    // Returns whether the sun's shadows are on.
    bool sun_shadow_enabled() const { return m_sun_enabled; }

    // One sun cascade's culling counts this frame, for stats.
    struct CascadeCulling {
        std::uint64_t candidates = 0, rejected = 0, submitted = 0, unbounded = 0,
                      compacted_groups = 0;
        std::uint64_t solid_draws = 0, alpha_draws = 0;
    };

    // Returns the culling counts of each sun cascade.
    const std::array<CascadeCulling, kSunCascades>& sun_culling() const { return m_sun_culling; }

    // One layer's culling counts against the camera this frame, for stats.
    struct CameraCulling {
        std::uint64_t candidates = 0, rejected = 0, submitted = 0, unbounded = 0;
    };

    // Returns the culling counts of each layer against the camera.
    const std::array<CameraCulling, kLayerCount>& camera_culling() const {
        return m_camera_culling;
    }

    // Replaces a layer's instances (live mobys, each frame).
    void set_instances(Layer layer, const std::vector<Instance>& instances);

    // Draws the faces of each of the level's swapped textures (LevelData::swapped_textures) with
    // the picture of the game's number in `numbers`; one the level does not have leaves the one
    // bound.
    void set_variants(const TextureVariants& numbers);

    // Draw distance (settings.h) for the ties and shrubs, from the camera at `eye` seeing through
    // `projection`: those beyond their draw distances (LevelData::draw_distances) times `scale` left
    // out, every one drawn at its most detailed LOD. A layer is grouped again only when one of its
    // instances changes, so the test holds back by a few units: an instance leaves only some way
    // past its distance, by straight-line distance however the camera turns; it comes back as soon
    // as the game would draw it. Scale 0 (Unlimited): the instances as loaded, never set again
    // unless a distance was in use.
    void choose_scenery(
        float scale,
        const renderer::Vec3& eye,
        const renderer::Mat4& projection,
        const renderer::Mat4& view = renderer::identity()
    );

    // ShrubProc's choice for the tick (GameProfile::shrub_draws), one per shrub as loaded: at
    // "Draw distance: Original" the shrubs' layer then keeps those it draws whole (choose_scenery)
    // and add_shrub_effects the rest. Empty, or not one per shrub: the draw distances alone.
    void set_shrub_draws(std::vector<ShrubDraw> draws);

    // The fading shrubs and the billboards drawn in place of the far ones, as the live mobys' list
    // takes them (Instance::blend 4 and 5), appended to `live`.
    void add_shrub_effects(std::vector<Instance>& live) const;
    bool shrub_draws_usable() const;
    void choose_shrub_lods(const renderer::Camera& camera, float scale, int height);

    // The ties' and the shrubs' class-to-world matrices as the game holds them this tick
    // (GameProfile::scenery_matrices), one per instance as loaded in each layer's order, the
    // matrix's first three columns and its translation; empty: drawn as loaded. An instance the
    // game moved leaves its layer and is drawn with the mobys (add_moved_scenery) where the game
    // puts it; one whose matrix the game zeroed, or that its record hides, is not drawn. A layer
    // is grouped again only when the set of moved instances changes.
    // A tie that a point light reaches (its list) is lit again with it each tick, as the game does.
    // A tie or shrub the wind sways (GameScenery::sway) leaves its layer the same way.
    void move_scenery(const GameScenery& scenery);

    // The instances move_scenery found moved, at their place now, appended to `live`, of the
    // scenery layers `layers` names (0 ties, 1 shrubs: the ones whose pass the game ran this tick);
    // `at`, when given, places each (scenery layer, instance, matrix now) for a frame drawn between
    // ticks.
    void add_moved_scenery(
        std::vector<Instance>& live,
        const std::array<bool, 2>& layers,
        const std::function<Mat4(std::size_t, std::size_t, const Mat4&)>& at = {}
    ) const;

    // Returns whether move_scenery found any tie or shrub moved or swayed.
    bool has_moved_scenery() const { return m_moved_count > 0 || m_swaying > 0; }

    // Draws each distant moby of `instances` as its low mesh. `captured` holds the same mobys at the
    // last tick: its spheres set the distance, as a blended moby's sphere is a wider bound that
    // comes and goes between frames.
    void choose_moby_lods(
        std::vector<Instance>& instances,
        std::span<const Instance> captured,
        const LevelData& level,
        const renderer::Vec3& eye,
        float scale
    );

    // Draws depth-tested rigid and skinned velocities into the caller's target, without changing history.
    bool motion_instance_visible(const Instance& instance, const renderer::Mat4& raster) const;
    void draw_motion(
        const renderer::Shader& shader,
        std::span<const MotionInstance> instances,
        const MotionView& view,
        renderer::TexturePool& textures,
        MotionSubmission submission = MotionSubmission::Batched
    );

    // Draws these mobys now, as the moby layer draws its own, into what is bound (the game's
    // render to a texture: the vendor's screens); the layer's own instances are kept.
    void draw_mobys(
        const std::vector<Instance>& instances,
        const renderer::FrameInput& input,
        renderer::RenderState& state
    );

    // One joint matrix of a palette, as the vertex shader takes it: four columns (the images of
    // the axes, then the translation, in the mesh's units), column-major.
    using JointColumns = std::array<float, 16>;

    // Replaces the joint palettes the mobys' instances index (Instance::palette), each frame.
    void set_palette(const std::vector<JointColumns>& matrices);
    // Replaces the displayed palette and mobys together, avoiding an upload of the old mobys.
    void set_moby_instances(
        const std::vector<Instance>& instances, const std::vector<JointColumns>& matrices
    );

    // The owned displayed palette, shared read-only with registered attachment providers.
    std::span<const renderer::Mat4> joint_palette() const { return m_palette_data; }

    // Draws requested visibility diagnostics using the displayed camera, never the culling camera.
    void draw_culling_debug(const renderer::FrameInput& input, renderer::RenderState& state);

    // Whether the layers other than terrain are drawn lit (the mesh shader's `lighting` switch).
    bool lighting = true;

    // Returns whether probe lighting is registered, on and has data.
    bool probes_active() const { return m_lighting && m_lighting->active(); }

    // Returns whether local lights are selected from the frame's depth on the GPU.
    bool needs_local_light_selection() const {
        return m_lighting && m_lighting->needs_local_light_selection();
    }

    // Builds local-light lists from the frame's depth.
    void select_local_lights(renderer::WorldDepth depth, const renderer::Camera& camera) {
        if (m_lighting) {
            m_lighting->select_local_lights(depth.texture, camera, depth.width, depth.height);
        }
    }

    // Turns the probe lighting on or off and sets its strength.
    void set_probe_lighting(bool enabled, float multiplier) {
        // Without registered lighting there is no probe lighting to switch.
        if (m_lighting) {
            m_lighting->set_lighting(enabled, multiplier);
        }
    }

    // The settings sweep's experiments (debug/capture.cpp): the blended passes of every layer
    // (static translucent texels, the mobys' translucent pass) left out, drawn without probe
    // light, or drawn with the full (not the cheaper) probe light.
    void set_sweep_translucent(bool off, bool unlit, bool full) {
        m_sweep_translucent_off = off;
        m_sweep_translucent_unlit = unlit;
        m_sweep_translucent_full = full;
    }

    // Another of the sweep's experiments: the mobys' glow, blended and metal passes left out (the
    // late passes other than their translucent one), to time them on a device.
    void set_sweep_moby_blended_off(bool off) { m_sweep_moby_blended_off = off; }

    // And another: every draw of the world's layers cut to its first triangle, in the prepass and
    // the colour passes alike. What is left is the cost of the draws themselves.
    void set_sweep_one_triangle(bool on) { m_sweep_one_triangle = on; }

    // Controls the GI-coloured edge light on essential gameplay objects.
    void set_gameplay_rim(bool enabled, float strength, float falloff) {
        m_gameplay_rim = {enabled ? strength : 0.0f, falloff};
    }

    // Compresses dim GI luminance for the rim only; exponent one leaves it unchanged.
    void set_gameplay_rim_lift(bool enabled, float exponent, float max_gain) {
        m_gameplay_rim_lift = {enabled ? exponent : 1.0f, max_gain};
    }

    // Sets the normal and view biases of the probe lookups, in scene units.
    void set_probe_bias(float normal, float view) {
        // Without registered lighting there are no probe lookups to bias.
        if (m_lighting) {
            m_lighting->set_bias(normal, view);
        }
    }

    // Shows or hides the probe placement overlay.
    void set_probe_spheres(bool shown, bool show_invalid = false) {
        // Without registered lighting there are no probes to show.
        if (m_lighting) {
            m_lighting->set_spheres(shown, show_invalid);
        }
    }

    // Shows generated ceiling sources through the registered lighting provider.
    void set_area_lights(bool shown) {
        // Ordinary rendering has no enhanced source diagnostics.
        if (m_lighting) {
            m_lighting->set_area_lights(shown);
        }
    }

    // Shows reflection diagnostics through the registered lighting provider.
    void set_medial_axis_debug(bool shown) {
        // Ordinary rendering has no reflection diagnostics.
        if (m_lighting) {
            m_lighting->set_medial_axis_debug(shown);
        }
    }

    // Shows the environment probes through the registered lighting provider.
    void set_environment_probe_debug(bool shown) {
        // Ordinary rendering has no environment probes to show.
        if (m_lighting) {
            m_lighting->set_environment_probe_debug(shown);
        }
    }

    // Publishes completed background lighting loads.
    void update_lighting() {
        if (m_lighting) {
            m_lighting->update_lighting();
        }
    }

    // Returns how ambient occlusion is lit: as the classic renderer does without probes or in the
    // original view, by the indirect light in the combined and indirect views, else unoccluded.
    renderer::AoLighting ao_lighting() const {
        // No probe light, or the original view: the classic occlusion.
        if (!probes_active() || m_lighting->mode() == 0) {
            return renderer::AoLighting::Legacy;
        }

        const int mode = m_lighting->mode();

        return mode == 1 || mode == 2 ? renderer::AoLighting::Indirect
                                      : renderer::AoLighting::Unoccluded;
    }

    // Sets the probe view (LevelLighting::mode); a value outside 0 to 4 is ignored.
    void set_probe_view(int view) {
        // The five probe views (LevelLighting::mode), and lighting registered to show them.
        if (m_lighting && view >= 0 && view <= 4) {
            m_lighting->set_mode(view);
        }
    }

    // Draws the probe placement overlay set_probe_spheres turned on.
    void draw_probe_spheres(const renderer::FrameInput& input, renderer::RenderState& state) {
        // Without registered lighting there are no probes to draw.
        if (m_lighting) {
            m_lighting->draw_spheres(input, state, m_hero_centre);
        }
    }

    // Eight point lights after the 16 directional sets: colour, position/radius.
    void set_point_lights(const std::array<float, 64>& lights) { m_point_lights = lights; }

    // Immutable frame light bank for registered lighting providers.
    const std::array<float, 64>& point_lights() const { return m_point_lights; }

    // Replaces this frame's point emitters, read by registered lighting providers.
    void set_point_emitters(std::vector<renderer::PointEmitter> lights) {
        m_point_emitters = std::move(lights);
    }

    // Returns this frame's point emitters.
    std::span<const renderer::PointEmitter> point_emitters() const { return m_point_emitters; }

    // Each point-lit moby's third light for the original lighting (colour, then world direction),
    // indexed by moby_light.x / 256 - 1 (mesh.vert); empty for a game whose moby program has none.
    void set_moby_point_lights(std::vector<std::array<float, 8>> lights) {
        m_moby_point_lights = std::move(lights);
    }

    // How the point lights (point_lights()) light the terrain, the ties and the shrubs
    // (mesh.vert); None for a game whose world programs take none.
    void set_point_light_rules(PointLightRules rules) { m_point_light_rules = rules; }

    // The game's fog for this frame (GameState): FOGCOL 0..1, the depths in raw units (game
    // units x 1024) and the GS F at them (255 = none). The world layers are fogged as the GS
    // fogs them: C = FOGCOL + (C - FOGCOL) x F / 255, F linear in camera depth, clamped.
    void set_fog(
        const std::array<float, 3>& colour,
        float near_depth,
        float far_depth,
        float near_f,
        float far_f
    );
    // Picture-only fog from the saved review camera, cleared when the camera is released.
    void set_review_fog(std::optional<renderer::world::WorldFog> fog);

    // Shared lighting for optional world materials outside the mesh renderer.
    std::string atmosphere_source() const;
    // Binds the atmosphere's inputs to a shader built with atmosphere_source().
    void bind_atmosphere(const renderer::Shader&) const;
    // Binds the light sets, the point lights, the hook's terrain lighting and the sun's shadows
    // for `camera` to a shader that lights surfaces as the world's do.
    void bind_surface_lighting(
        const renderer::Shader& shader, const renderer::Camera& camera
    ) const;

    // The game's occlusion mask this tick (std::nullopt when the game has none).
    void set_game_pvs(const std::optional<Pvs::Mask>& mask) { m_pvs.game = mask; }

    // The light bank the mobys are lit from this frame (16 sets of 16 floats, as the game holds
    // it); until set, the level's exported sets.
    void set_light_sets(const std::vector<float>& sets) {
        // A bank of any other size is not the game's and is ignored.
        if (sets.size() == std::size_t{16} * 16) {
            m_light_sets = sets;
        }
    }

    // Returns the level's own sun direction, or the fill light's when `fill`; none when it is
    // zero or not finite.
    std::optional<renderer::Vec3> authored_light_direction(bool fill) const;
    renderer::Vec3 authored_light_colour(bool fill) const;

    // Sets the user's directional light controls: the fill light on or off, the fill's direction
    // and colour overrides (none keeps the level's) and the sun's and the fill's intensities.
    void set_directional_light_controls(
        bool fill_enabled,
        std::optional<renderer::Vec3> fill_direction,
        std::optional<renderer::Vec3> fill_colour,
        std::array<float, 2> intensity
    ) {
        m_fill_light_enabled = fill_enabled;
        m_fill_direction_override = fill_direction;
        m_fill_colour_override = fill_colour;
        m_directional_intensity = intensity;
    }

private:
    // Returns the selected preview clip matrix, or no value when its shadow maps are unavailable.
    [[nodiscard]] std::optional<renderer::Mat4> inspection_clip(
        const renderer::FrameInput& input
    ) const;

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

    // Uses `shader` for the velocity draw and binds what every draw of it reads: the surface layer,
    // `view`'s matrices and size, both palettes and a record buffer the descriptor can name.
    void bind_motion_view(const renderer::Shader& shader, const MotionView& view);
    // Builds stable pose records and batches; multi-material models retain instance-major order.
    void prepare_motion_batches(std::span<const MotionInstance> instances);
    void prepare_motion_ranges(std::uint32_t model);
    // Draws the prepared pose-buffer batches using existing geometry and alpha textures.
    void draw_motion_batches(const renderer::Shader& shader, renderer::TexturePool& textures);
    renderer::world::RecordBuffer
        m_motion_records;                       // Owned current/previous poses and opacity flags.
    renderer::world::Words m_motion_words;      // Reused CPU packing storage.
    std::vector<MotionBatch> m_motion_batches;  // Consecutive compatible instance runs.
    std::vector<std::vector<MotionRange>> m_motion_ranges;  // Per-model alpha coverage runs.
    std::vector<unsigned> m_motion_groups;  // Model-to-VAO lookup rebuilt for the live layer.
    bool m_motion_records_ready = false;    // Includes the reference path's empty record.
    // Draws one temporal object using the existing geometry VAO and current joint palette.
    void draw_motion_instance(
        const renderer::Shader& shader,
        const MotionInstance& instance,
        renderer::TexturePool& textures
    );
    // Applies original alpha coverage to each material run of a temporal object.
    void draw_motion_materials(
        const renderer::Shader& shader,
        std::uint32_t model,
        renderer::TexturePool& textures,
        int instances = 1,
        bool floats_on_water = false,
        bool batched = false
    );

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
    struct Group {
        // Instance flags all its instances share (their grouping key).
        bool hero_shadow_caster = false;
        bool gameplay_essential = false;
        bool floats_on_water = false;
        bool no_script_emission = false;
        bool shadow_solid_instances = false;        // tint/glow cannot discard opaque static faces
        std::uint32_t model = 0;                    // The scene model drawn.
        int blend = 0;                              // Instance::blend of all its instances
        std::array<float, 2> tint_alpha{0.f, 0.f};  // Conservative range of effect instance alphas.
        unsigned vao = 0;        // The model's vertex array with this group's instance buffer.
        unsigned instances = 0;  // instance buffer
        int count = 0;           // The instances in it.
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
        unsigned pvs_vao = 0, pvs_instances = 0;
        int pvs_count = 0;
        bool pvs_valid = false;
        Pvs::Mask pvs_mask{};
        // The instances the PVS and the camera both leave; valid for `camera_clip`.
        unsigned camera_vao = 0, camera_instances = 0;
        int camera_count = 0;
        bool camera_valid = false;
        renderer::Mat4 camera_clip{};
    };

    // Checks whether the registered transport provider can prepare stable graph declarations.
    bool can_prepare_atmosphere(const renderer::FrameInput& input) const;
    // Prepares current shadows and transport once, within a caller-owned execution scope.
    void prepare_atmosphere_inputs(const renderer::FrameInput& input, renderer::RenderState& state);
    // Prepares transport before terrain colour when the level has no sky bucket.
    void prepare_atmosphere(const renderer::FrameInput& input, renderer::RenderState& state);
    // Queues authored sky `shells` and, unless they lie under the sprites, the transport overlay
    // after preparing their shadow/atmosphere inputs.
    void record_sky(
        const renderer::FrameInput& input, renderer::RenderState& state, SkyShells shells
    );
    // Executes eligible shadows, transport and sky from one shared plan; references stay immediate.
    void render_sky(
        const renderer::FrameInput& input, renderer::RenderState& state, SkyShells shells
    );
    // Declares the prepared level streams and possible material reads before classic colour draws.
    renderer::RasterInputs classic_colour_inputs(
        Layer layer,
        renderer::RenderState& state,
        const renderer::GpuCullView& view,
        bool inspection
    );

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

    // Returns whether a primitive draws in the colour pass (material_pass_visible): with `authored`
    // materials, all but retail chrome unless the hook keeps it original; else all but the
    // enhanced-only replacements.
    bool colour_material_visible(
        const Primitive& primitive, const Material& material, std::uint32_t model, bool authored
    ) const;
    // Prepares visible static and moby streams and sampled images for the colour round.
    PreparedLayerColour prepare_layer_colour(const LayerColourDraw& draw);
    // Draws existing material runs using visibility and instance streams prepared by draw_layer;
    // `prepared_colour` when the layer's colour was prepared (prepare_layer_colour).
    void draw_visible_layer(
        const LayerColourDraw& draw, const PreparedLayerColour* prepared_colour
    );
    // Publishes the frame's shadow map sizes, distances and culling counts.
    void report_shadow_maps() const;
    // Aims the hero's map at the hero, tilting toward straight down while he is in the air, or,
    // in space (`ship`), at the ship's hull.
    void aim_hero_shadow(const renderer::FrameInput& input, bool ship);
    // Draws the hero's map into a separate target of its own, made on first use; false when its
    // images cannot be made.
    bool draw_separate_hero_map(renderer::RenderState& state);
    // Updates the hero projection and renders its separate map when the atlas is unavailable.
    void prepare_hero_shadow(const renderer::FrameInput& input, renderer::RenderState& state);
    // Returns the box of every bounded group of every layer but the sky, low then high; empty
    // (low above high) when there is none.
    [[nodiscard]] std::array<renderer::Vec3, 2> caster_box() const;
    // Fits the sun's cascades, and in space the fill's, to the frame's camera and the casters'
    // `box`. Throws std::exception on a camera the cascades cannot use.
    void fit_sun_cascades(
        const renderer::FrameInput& input, const std::array<renderer::Vec3, 2>& box
    );
    // Fits the space fill light's cascade, and the ship's fill map when its sun map is ready.
    void fit_fill_cascades(
        const renderer::FrameInput& input, const std::array<renderer::Vec3, 2>& box
    );
    // Draws each cascade, the fill and the ship's fill into separate targets, made on first use;
    // false when a target's images cannot be made.
    bool draw_separate_sun_maps(renderer::RenderState& state);
    // Records sun map `i` of `map_count` into its separate target.
    void record_separate_sun_map(
        unsigned i, bool ship_fill, bool last, renderer::RenderState& state
    );
    // Updates cascade/caster views and renders separate maps when the atlas is unavailable.
    void prepare_sun_shadow(const renderer::FrameInput& input, renderer::RenderState& state);
    // Joins an active lighting plan, or executes shadow production before atmosphere consumes it.
    void prepare_shadows(const renderer::FrameInput& input, renderer::RenderState& state);
    // Prepares stable shadow allocations and scoped caster callbacks without forcing execution.
    void prepare_shadow_passes(const renderer::FrameInput& input, renderer::RenderState& state);
    // Sizes the shadow targets for `quality`; a new size frees them all to be made again.
    void set_shadow_quality(renderer::ShadowQuality quality);
    // Builds the atlas's depth programs and target. False, with `error`, when one fails.
    bool make_shadow_atlas(std::string& error);
    // Records atlas casters through the depth graph after preparing any persistent static caches.
    void draw_shadow_atlas(renderer::RenderState& state);
    // Unbinds earlier shadow sampling and refreshes the five atlas matrices and draw buckets.
    void prepare_shadow_atlas_draws();
    // Clears depth and optionally unused attachment contents before a complete atlas refresh.
    void clear_shadow_atlas(bool discard);
    // Records the unchanged sun/hero draw buckets, retaining copied static depth when requested.
    void record_shadow_atlas(
        unsigned scrolling, bool cache, bool discard, renderer::RenderState& state
    );
    // Clears and draws only the atlas views of `views` (one bit each, the hero's after the sun's):
    // one pass of a frame that keeps other cascades (shadow-far-alternate).
    void record_shadow_atlas_views(
        unsigned views, bool discard, renderer::RenderState& state, unsigned static_cached = 0
    );
    // True when sun cascade `i`, drawn last frame, still covers every receiver of this frame's
    // slice, casters and filter margin included.
    [[nodiscard]] bool cascade_still_fits(unsigned i) const;
    // Chooses the far cascades kept from the last frame, by the alternation the options pick.
    void choose_kept_cascades();
    // Keeps the far cascades the last frame drew in place of this frame's while this frame's
    // receivers fit inside them (shadow-far-alternate); sets m_kept_cascades.
    void keep_far_cascades(bool level_bounds);
    // Restores the world target and releases attachment contents no lighting pass samples.
    void finish_shadow_atlas(bool discard, const renderer::RenderState& state);
    // Finishes unused attachment cleanup and publishes counters after every deferred shadow producer.
    void complete_shadow_atlas(
        const renderer::RenderState& state,
        bool discard,
        renderer::FrameStats before,
        unsigned rerendered
    );
    // Which casters a shadow map draws: all of them, or, for the static shadow cache (R-18), the
    // static layers (terrain, ties, shrubs) into the cache or the mobys over a copy of it.
    enum class ShadowCasters : std::uint8_t {
        All,
        Static,
        Dynamic,
        StaticOpaque,  // Persistent coverage: opaque, unskinned static layers only.
        DynamicAlpha,  // Mobys and all static coverage that can require alpha testing.
        FarStatic,     // Static nonfloating ties and shrubs, including cutouts.
        FarDynamic,    // Terrain, mobys, animated and floating scenery.
    };

    // A cache key decision is made before callbacks can change any persistent contents.
    struct StaticShadowUpdate {
        std::array<StaticShadowKey, kSunCascades> keys{};  // New complete cache identities.
        std::array<bool, kSunCascades> missed{};           // Rectangles that need redrawing.
        unsigned count = 0;                                // Number of changed cascades.
        unsigned last = 0;   // Last changed cascade flushes draw buckets.
        bool fresh = false;  // A new allocation needs a complete clear.
    };

    // Compares current caster views with retained cache keys without issuing GPU commands.
    StaticShadowUpdate static_shadow_update(
        unsigned mask = (1u << kSunCascades) - 1, bool far_only = false
    ) const;
    // Allocates a cache matching the atlas, retaining the original all-caster fallback on failure.
    bool make_static_shadow_target();
    // Clears the entire fresh cache, or only changed cascade rectangles of an existing cache.
    void clear_static_shadow_updates(const StaticShadowUpdate& update);
    // Records changed static casters as one graph phase after its clear/preserve declaration.
    void record_static_shadow_updates(
        const StaticShadowUpdate& update, renderer::RenderState& state, bool far_only = false
    );
    // Copies cached depth into the dynamic atlas, preserving rectangles outside a partial update.
    void copy_static_shadow_depth(unsigned mask = (1u << kSunCascades) - 1, bool partial = false);
    // Updates changed static cascades and copies cached depth into the atlas; returns the update count.
    // An absent cache on allocation failure tells the caller to clear and draw all casters instead.
    unsigned draw_cached_cascades(
        renderer::RenderState& state,
        unsigned mask = (1u << kSunCascades) - 1,
        bool far_only = false
    );
    // Binds `framebuffer`, the atlas or the cache, for depth-only shadow drawing over all of it.
    void begin_shadow_target(unsigned framebuffer);
    // Publishes cascade and geometry rejection counters after the queued caster draws record.
    void report_sun_culling() const;

    // One shadow map draw_shadow_map draws: the hero's or a sun cascade's, its target, size and
    // matrix, the casters it takes, and where in the atlas it goes.
    struct ShadowMapRequest {
        unsigned target = 0;                           // A separate map's framebuffer.
        int resolution = 0;                            // The map's side, in texels.
        renderer::Mat4 matrix = renderer::identity();  // World to the map's clip space.
        bool hero = false;                             // The hero's map, not a sun cascade's.
        bool separate_hero = false;                    // The hero's casters have their own map.
        unsigned cascade = kSunCascades;               // The sun cascade; kSunCascades for none.
        int atlas_view = -1;                           // The atlas view; -1 for a separate map.
        bool flush_atlas = false;                      // Draw the atlas's queues at the end.
        ShadowCasters casters = ShadowCasters::All;    // The casters drawn.
        bool cached_terrain = false;                   // Terrain is included in far static depth.
        const std::array<int, 4>* region = nullptr;    // The rectangle drawn; null for all.
    };

    // Draws the casters `map` names into its shadow map: the hero's or a sun cascade's, into its
    // atlas view or its own target, and into its region when it has one.
    void draw_shadow_map(const ShadowMapRequest& map, renderer::RenderState& state);
    // Draws the atlas's world views: each sun cascade (the casters `scrolling` and `cache`
    // leave to it) and, in space, the ship's fill map.
    void draw_atlas_world_views(
        unsigned scrolling, bool cache, renderer::RenderState& state, unsigned views = ~0u
    );
    // Draws the hero's map into its atlas view, flushing the queued draws.
    void draw_atlas_hero_map(renderer::RenderState& state);
    // Records a pass of its own for each group of adjacent views the cascades `kept` leave to
    // redraw.
    void record_kept_atlas_passes(
        unsigned kept, bool discard, renderer::RenderState& state, unsigned static_cached = 0
    );
    // Queues the atlas's completion after its last pass and binds the frame's target again.
    // `before` and `rerendered` are the frame's counts for the report.
    void finish_atlas_frame(
        renderer::RenderState& state, bool discard, renderer::FrameStats before, unsigned rerendered
    );
    // Records the one pass that draws the whole atlas.
    void record_full_atlas_pass(
        unsigned scrolling, bool cache, bool discard, renderer::RenderState& state
    );
    // Binds `map`'s own target and clears it, timing the clear when `detailed_timing`.
    static void begin_separate_shadow_map(const ShadowMapRequest& map, bool detailed_timing);
    // Independent toroidal caches; any failed cascade falls back to ordinary atlas drawing.
    void prepare_scrolling_shadows(
        renderer::Vec3 direction, renderer::Vec3 low, renderer::Vec3 high
    );
    // Makes `cascade`'s scrolling cache targets on first use. False when they cannot be made
    // (Vulkan only), so the cascade is drawn whole in the atlas.
    bool make_scrolling_target(unsigned cascade);
    // Records dirty physical strips as one complete-clear or preserved-depth graph phase.
    void draw_scrolling_regions(unsigned cascade, renderer::RenderState& state);
    // Redraws each scrolling cascade's exposed strips; returns a bit per cascade that scrolls.
    unsigned update_scrolling_shadows(renderer::RenderState& state);
    // Draws sun cascade `cascade`'s static opaque casters back into its atlas rectangle, after its
    // composition with the scrolling cache failed.
    void restore_static_casters(unsigned cascade, renderer::RenderState& state);
    // Combines cached opaque and dynamic depth, restoring atlas casters when composition fails.
    void combine_scrolling_shadows(unsigned mask, renderer::RenderState& state);
    // Frees every cascade's scrolling targets and forgets its grid.
    void release_scrolling_shadows();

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
    static void upload_split_vertices(
        std::span<const Vertex> vertices, const LevelData* level = nullptr
    );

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

    MeshBuffers buffers_of(std::uint32_t model) const;
    // The compact vertex array shadow casting shares between the groups of one set of buffers.
    Group& shadow_compact_of(std::uint32_t model);
    // Points the instance attributes at the bound instance buffer, one step per instance.
    static void point_instance_attributes();
    Group make_group(std::uint32_t model);
    // Adds the anchor of each instance of floating `group` with a finite place to `anchors`.
    static void add_floating_anchors(
        const Group& group, std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors
    );
    void point_positions(const MeshBuffers& buffers) const;
    void sync_position_stream();
    void fill_group(Group& g, const std::vector<InstanceData>& list, unsigned usage);
    // Sets the ship's hull sphere from the ship's shadow parts among the mobys `instances`, when
    // its anchor part is there.
    void find_ship_hull(const std::vector<Instance>& instances);
    // Finds the hero among the mobys `instances`: the instance the wetness follows and his centre.
    void find_hero(const std::vector<Instance>& instances);
    // Notes each moby model's class texture scroll (Instance::uv_scroll) from the mobys
    // `instances`, for set_group_uniforms.
    void find_uv_scrolls(const std::vector<Instance>& instances);
    // Groups `layer`'s `instances` again, its groups kept idle for reuse.
    void regroup_layer(Layer layer, const std::vector<Instance>& instances);
    // Groups `instances` of `layer` by model and flags (group_key) into the layer's groups, reusing
    // idle ones of the same model, with their culling bounds. `live`: sent again every frame.
    void build_groups(Layer layer, const std::vector<Instance>& instances, bool live);
    // Fills m_grouping's lists with `instances` by key, in first-seen order; returns how many.
    std::size_t group_instances(const std::vector<Instance>& instances);
    // Returns an idle group of `layer` with `model`, or a new one.
    Group take_group(Layer layer, std::uint32_t model);
    // Sets `g`'s caster bounds per instance, and the GPU culler's copy on Vulkan; `spheres` are
    // the instances' world spheres.
    void set_caster_bounds(
        Group& g, const std::vector<std::array<float, 4>>& spheres, bool sphere_off
    ) const;
    // Gives a lone static instance of `layer` a box per shadow geometry chunk.
    void set_shadow_geometry_bounds(Group& g, Layer layer) const;
    // Gives `g` a box around its instances' when `may_bound` and all are trusted.
    static void merge_group_box(Group& g, bool may_bound);
    // Returns `instances`, or `out` filled with them and a depth-only copy (blend 6) before each one
    // that fades whole (Instance::fades_whole). Seen first, the copy's group draws first.
    static const std::vector<Instance>& with_fade_depth(
        const std::vector<Instance>& instances, std::vector<Instance>& out
    );
    // build_groups' parts, also for set_instances' in-place path (level_renderer.cpp says more).
    static std::uint32_t group_key(const Instance& instance);
    InstanceData instance_data(const Instance& instance) const;
    bool single_joint_candidate(const Instance& instance) const;
    static void pad_bounds(CasterBounds& bounds);
    static void float_bounds(CasterBounds& bounds, const renderer::Vec3& anchor);
    static CasterBounds instance_bounds(
        const Model& shape,
        const InstanceData& data,
        const std::array<float, 4>& sphere,
        bool sphere_off,
        bool floats_on_water = false
    );
    static renderer::GpuCullBounds gpu_cull_bounds(
        const CasterBounds& bounds, const InstanceData& data, std::uint16_t occlusion
    );
    static bool solid_shadow_instances(const std::vector<InstanceData>& instances);
    static bool moby_sphere_culling_off();
    static bool same_palette(
        const std::vector<JointColumns>& matrices,
        const std::vector<JointColumns>& sent,
        std::size_t texels
    );
    // set_instances' in-place path for the mobys (moby-pose-in-place, RENDER_PERF.md R-16):
    // remember_mobys notes where build_groups put each moby, rewrite_mobys writes the next call's
    // poses there when the mobys and their order are the same, and returns false when they are not.
    void remember_mobys(const std::vector<Instance>& instances);
    bool rewrite_mobys(const std::vector<Instance>& instances);
    // Writes moby `instance`, at place `n` of the layout, into its group's slot; its bounds again
    // only when its pose or sphere moved.
    void rewrite_moby(std::size_t n, const Instance& instance);

    // The changed rows of a palette upload, in up to eight runs of neighbours.
    struct PaletteRuns {
        std::array<std::pair<std::size_t, std::size_t>, 8> runs{};  // Each run's first row and end.
        std::size_t count = 0;         // The runs, past eight when there were more.
        std::size_t changed_rows = 0;  // The rows that changed.

        // Adds changed `row` to the last run when it follows it, else as a new run.
        void add(std::size_t row);
    };

    // Copies each of `rows` rows of `matrices` (the last padded with zeros) that differs from
    // `held` into it; returns the rows that changed.
    static PaletteRuns copy_changed_rows(
        const std::vector<JointColumns>& matrices, std::vector<JointColumns>& held, std::size_t rows
    );
    // Sends the palette's `found` changed rows of `rows`: run by run when they are few, else all.
    void send_changed_palette_rows(const PaletteRuns& found, std::size_t rows) const;
    // Sends all `rows` rows of `matrices` to the palette texture, growing it when they do not fit.
    void send_whole_palette(const std::vector<JointColumns>& matrices, std::size_t rows);
    bool upload_palette(const std::vector<JointColumns>& matrices);
    // Returns `group`'s instances culled on the GPU for `view` (Vulkan); an empty batch elsewhere.
    renderer::GpuInstanceBatch gpu_batch(const Group& group, const renderer::GpuCullView& view);
    // Draws `count` indices from `first` of `instances` instances: through the GPU-culled `batch`
    // when it is one, else a plain instanced draw.
    void submit_instances(
        renderer::GpuInstanceBatch batch,
        unsigned first,
        unsigned count,
        int instances,
        int short_base = -1
    );

    // The scene's models, the level's then the copies upload sorts by material, then those
    // add_loaded_models added.
    std::vector<Model> m_models;

    [[nodiscard]] std::uint32_t material_model(std::uint32_t model) const {
        return model < m_models.size() ? m_models[model].material_source.value_or(model) : model;
    }

    // A model's distinct materials for the classic pass, and whether any is cutout or metal.
    struct ClassicMaterials {
        std::vector<int> slots;  // Its material indices, each once.
        bool cutout = false;     // True when one of them is cutout.
        bool metal = false;      // True when one of them is metal.
    };

    // One per model, as m_models.
    std::vector<ClassicMaterials> m_classic_materials;
    // The animated scenery layer as loaded, and the spins animated_instances applies to it.
    std::vector<Instance> m_animated_base;
    std::vector<SpinAnimation> m_spins;

    // choose_scenery: per layer (the ties, the shrubs) the instances as loaded, their draw
    // distances, their bounds' world centres and whether each is drawn now, 1 or 0 (empty while
    // the setting is off). A layer whose export has no distances is never chosen; its source is
    // kept for the instances the game moves (move_scenery).
    struct Scenery {
        std::vector<Instance> source;
        std::vector<float> distances;
        std::vector<renderer::Vec3> centres;
        std::vector<std::uint8_t> drawn;
        std::vector<std::uint32_t> render_models;
    };

    struct TieLod {
        float distance;
        std::uint32_t model;
    };

    std::vector<std::vector<TieLod>> m_tie_lods;
    std::vector<bool> m_tie_lod_morph;
    std::vector<renderer::Vec3> m_tie_morph_padding;
    renderer::world::RecordBuffer m_tie_morph_records;
    unsigned m_tie_morph_first = 0, m_tie_morph_count = 0;
    float m_tie_morph_scale = 1.f;
    bool tie_morphing_model(std::uint32_t model) const;

    bool geometry_morph_active() const { return m_terrain_morph_count || m_tie_morph_count; }

    std::unordered_map<std::uint64_t, std::uint32_t> m_moby_lod_history;

    struct TerrainLodRange {
        std::uint32_t first = 0;
        std::uint32_t count = 0;
    };

    struct TerrainLodBinding {
        std::uint32_t model = 0;
        std::uint32_t primitive = 0;
        std::array<TerrainLodRange, 3> ranges{};
    };

    struct TerrainLodFragment {
        renderer::Vec3 centre{};
        float radius = 0;
        float distance = 0;
        std::array<bool, 3> available{true, false, false};
        unsigned selected = 0;
        bool morph = false;
        std::vector<TerrainLodBinding> bindings;
    };

    std::vector<TerrainLodFragment> m_terrain_lods;
    bool m_terrain_lod_active = false;
    std::uint64_t m_terrain_lod_revision = 0;
    renderer::world::RecordBuffer m_terrain_morph_records;
    unsigned m_terrain_morph_first = 0;
    unsigned m_terrain_morph_count = 0;
    std::array<float, 4> m_terrain_morph_depth{};
    renderer::Vec3 m_terrain_morph_padding{};
    float m_terrain_morph_scale = 1.f;
    void choose_terrain_lods(
        const renderer::Vec3& eye, float scale, float reach, const renderer::Mat4& view
    );
    void bind_terrain_morph(const renderer::Shader& shader, Layer layer) const;
    void set_terrain_morph_enabled(const renderer::Shader& shader, Layer layer) const;
    bool choose_tie_lods(Scenery& scenery, const renderer::Vec3& eye, float scale) const;

    // The scenery layers, in the order m_scenery, m_moved and GameScenery::matrices index them.
    static constexpr std::array<Layer, 2> kSceneryLayers{Layer::Ties, Layer::Shrubs};
    std::array<Scenery, kSceneryLayers.size()> m_scenery;  // One per scenery layer.

    // move_scenery: per layer, each instance's state (0 as loaded, 1 moved, 2 removed) and its
    // matrix now; the instances a layer leaves out for it. `checked`: whether the game's matrices
    // were found to be the loaded ones (per layer: -1 not yet, 0 no, 1 yes).
    struct MovedScenery {
        std::vector<std::uint8_t> state;
        std::vector<Mat4> matrix;
        // A tie's matrix, light set and point lights when it was last lit again
        // (relight_moved_tie); lit_set 0xFF: its colours as loaded.
        std::vector<Mat4> lit;
        std::vector<std::uint8_t> lit_set;
        std::vector<std::array<float, 32>> lit_points;
        int checked = -1;
    };

    // The ties' relighting data (LevelData::tie_relight_classes, tie_relight, tie_slots) and their
    // colours as loaded, for putting a tie back.
    std::vector<TieRelightClass> m_tie_relight_classes;
    std::vector<TieRelight> m_tie_relight;
    std::vector<std::uint32_t> m_tie_slots;
    std::vector<std::uint32_t> m_light_colours;
    // The shrubs' relighting data (LevelData::shrub_relight_classes, shrub_relight).
    std::vector<std::array<std::array<std::int16_t, 4>, 24>> m_shrub_relight_classes;
    std::vector<LevelData::ShrubRelight> m_shrub_relight;
    // Returns the 24 colours LightShrubs gives a shrub with `relight` at `matrix`, its point lights
    // merged from the record's `list` and `centre`, as RGBA bytes.
    [[nodiscard]] std::array<std::uint32_t, 24> game_shrub_colours(
        const LevelData::ShrubRelight& relight,
        const Mat4& matrix,
        std::uint16_t list,
        const std::array<float, 4>& centre
    ) const;
    // Lights shrub `i` again by `matrix` and the point lights `list` names, merged from `centre`
    // (nullptr: its colours as loaded), into the light texture.
    void relight_shrub(
        std::size_t i, const Mat4* matrix, std::uint16_t list, const std::array<float, 4>& centre
    );
    // Writes `colours` into the light texture's copy from texel `first`; flush_light_colours
    // uploads what changed.
    void upload_light_colours(std::size_t first, std::span<const std::uint32_t> colours);
    // Sends light texels `from` to `to` to the bound light texture: as they are within one row,
    // else their whole rows.
    void upload_light_rows(std::size_t from, std::size_t to) const;
    // Uploads the texels upload_light_colours changed, in a few runs, not one per instance: each
    // upload is a copy with its own barriers on the GPU.
    void flush_light_colours();
    // The light texture's texels as the GPU has them, and the texel spans changed since the last
    // flush.
    std::vector<std::uint32_t> m_light_texels;
    std::vector<std::pair<std::size_t, std::size_t>> m_light_dirty;
    // Lights tie `i` again by `matrix` and `points` (nullptr: its colours as loaded) into the
    // light texture.
    void relight_moved_tie(
        std::size_t i,
        const Mat4* matrix,
        std::span<const TiePointLight> points = {},
        const std::array<float, 4>& sphere = {}
    );
    std::array<MovedScenery, kSceneryLayers.size()> m_moved;  // One per scenery layer.
    std::vector<int> m_mod_hidden_ties;  // GameScenery::mod_hidden_ties, sorted
    std::size_t m_moved_count = 0;       // instances moved now, over both layers
    // GameScenery::sway as move_scenery last took it, and how many instances sway now.
    std::array<std::vector<std::array<float, 2>>, kSceneryLayers.size()> m_sway;
    std::size_t m_swaying = 0;
    // Takes scenery layer `k`'s wind lean `sway` for the tick, adding its swaying instances to
    // m_swaying; returns whether the set of its swaying instances changed.
    bool sway_layer(std::size_t k, const std::vector<std::array<float, 2>>& sway);
    // Returns whether instance `i` of scenery layer `k` sways now.
    [[nodiscard]] bool swaying(std::size_t k, std::size_t i) const;
    // Returns `matrix` leaned by the sway of instance `i` of scenery layer `k`: each column's x
    // and y move by its z times it.
    [[nodiscard]] Mat4 swayed(std::size_t k, std::size_t i, Mat4 matrix) const;
    // A layer's instances as the scene draws them: its chosen ones (choose_scenery) or all of
    // them, without the ones the game moved or removed.
    std::vector<Instance> resident_scenery(std::size_t k) const;
    // Gives the drawn terrain chunk's primitives the game's occlusion words, and makes the cached
    // visible lists stale when they or the far cull changed.
    void apply_terrain_occlusion(const GameScenery& game);
    // The first time scenery layer `k` is moved: checks the game's matrices `now` are its loaded
    // instances' (nine in ten), and sizes its moved state.
    void check_scenery_order(std::size_t k, const std::vector<std::array<float, 12>>& now);
    // Returns how the game holds an instance loaded with matrix `m` now that its matrix is `g`:
    // as loaded (0), moved (1, `w` set to `g` made 4 by 4), or zeroed or `gone` (2).
    static std::uint8_t moved_state(
        const Mat4& m, const std::array<float, 12>& g, bool gone, Mat4& w
    );
    // Sorts scenery layer `k`'s instances by the game's matrices and lights again those moved or
    // reached; true when any instance's state changed.
    bool move_layer(std::size_t k, const GameScenery& game);
    // Lights shrub `i` of layer `k` again at `where` (`moved_now`: the game moved it) when it or
    // the point lights reaching it changed.
    void relight_scenery_shrub(
        std::size_t k, std::size_t i, bool moved_now, const Mat4& where, const GameScenery& game
    );
    // Lights tie `i` of layer `k` again at `where` (`moved_now`: the game moved it) when it or the
    // point lights reaching it changed.
    void relight_scenery_tie(
        std::size_t k, std::size_t i, bool moved_now, const Mat4& where, const GameScenery& game
    );
    // Draws whole each shrub ShrubProc drew opaque this tick; true when the drawn set changed.
    bool choose_replayed_shrubs(Scenery& scenery) const;
    // Keeps each instance within its draw distance times `scale` and `reach` of `eye`, with a
    // margin to leave; true when the drawn set changed (or `first`, nothing was drawn yet).
    static bool choose_by_distance(
        Scenery& scenery, bool first, const renderer::Vec3& eye, float scale, float reach
    );
    // Whether instance `i` of scenery layer `k` is a tie a mod hides.
    bool mod_hidden(std::size_t k, std::size_t i) const;
    // set_shrub_draws: the tick's choice; per shrub as loaded its billboard's model (-1 none) and
    // its average lit colour (0x80 = 1.0), the billboard's.
    std::vector<ShrubDraw> m_shrub_draws;
    std::vector<int> m_shrub_billboards;
    std::vector<std::array<float, 4>> m_shrub_colours;
    // Authored billboard width, height, bottom offset and cross-fade distance per instance.
    std::vector<std::array<float, 4>> m_shrub_lod_shapes;
    // Per model and primitive, whether every vertex is opaque enough to cast a solid shadow.
    std::vector<std::vector<bool>> m_shadow_solid_primitives;
    std::vector<std::array<float, 2>> m_moby_vertex_alpha;
    // Both solid-shader eligibility modes, rebuilt with geometry/materials on level upload.
    std::vector<std::array<std::vector<ShadowDrawRange>, 2>> m_static_shadow_ranges;
    // Per model, its shadow geometry in chunks with their boxes (Group::shadow_geometry_bounds).
    std::vector<std::vector<ShadowGeometryRange>> m_shadow_geometry;
    std::vector<std::uint8_t> m_prepass_coverage;  // Static solid/cutout material passes per model.
    std::vector<std::array<float, 2>> m_uv_scroll;  // Per model, the mobys' class texture scroll.
    std::array<std::uint64_t, 2> m_shadow_geometry_indices{};  // Tested and rejected indices.
    std::vector<std::uint8_t>
        m_static_shadow_coverage;  // Alpha-tested (1) and permanent opaque (2).

    // The compact vertex array shadow casting fills for groups of the level's buffers.
    Group m_shadow_compact;
    // Scratch lists of the instances a cascade or the camera leaves, reused between groups.
    std::vector<InstanceData> m_shadow_survivors;
    std::array<CascadeCulling, kSunCascades> m_sun_culling{};  // This frame's counts.
    std::vector<InstanceData> m_camera_survivors;
    // The level's visibility sets, and the game's mask when it gives one (set_game_pvs).
    Pvs m_pvs;

    // The view inputs whose GPU batches can be reused within one recording.
    struct CameraVisibility {
        renderer::Mat4 clip{};        // The camera's clip matrix.
        Pvs::Mask mask{};             // The PVS mask.
        std::uint64_t recording = 0;  // The GPU recording they were made in; 0 none.
        bool culling_off = false;     // Whether camera culling was off.
    };

    // Instance updates invalidate their layer; a new recording or view rebuilds its batches.
    std::array<CameraVisibility, kLayerCount> m_camera_visibility{};
    // A scratch list of the instances the PVS leaves, reused between groups.
    std::vector<InstanceData> m_pvs_survivors;

    // A terrain model's primitives the PVS mask leaves, their indices packed in a buffer of their
    // own when some were left out; made again only when the mask changes.
    struct PvsModel {
        Pvs::Mask mask{};                   // The mask it was made for.
        bool valid = false;                 // False until made, or after the words change.
        bool filter = false;                // Whether PVS and terrain visibility were applied.
        unsigned indices = 0;               // The packed index buffer; 0 until needed.
        std::size_t index_bytes = 0;        // Its size; 0 when the original stream suffices.
        std::size_t rejected = 0;           // The primitives left out.
        std::vector<Primitive> primitives;  // The kept ones, at their packed offsets.
    };

    // Prepares the original or material-sorted index stream for this frame's terrain mask.
    const PvsModel& prepare_terrain_indices(
        std::uint32_t model, const Pvs::Mask& mask, bool filter
    );
    // Returns whether a terrain primitive is drawn: of the drawn chunk, inside the far cull and
    // shown by `mask`.
    bool terrain_primitive_visible(const Primitive& primitive, const Pvs::Mask& mask) const;

    // Terrain filtering must preserve material runs instead of leaving holes
    // in the sorted index buffer and turning each fragment into another draw.
    std::vector<std::uint32_t> m_cpu_indices;

    // A see-through model's indices with their winding repaired (prepare_transparent_winding),
    // drawn in place of its own.
    struct RepairedWinding {
        unsigned buffer = 0;            // The repaired indices; 0 when none were made.
        std::uint32_t first_index = 0;  // The first rendered index they stand in for.
        std::size_t bytes = 0;          // The buffer's size.
        bool checked = false;           // True once the model was looked at.
    };

    std::vector<RepairedWinding> m_repaired_winding;  // One per model.
    // True when `group` shows its back faces: alpha blended, cutout, or, when `authored`, glass.
    [[nodiscard]] bool shows_back_faces(const Group& group, bool authored) const;
    // Repairs the winding of `model`'s triangles and uploads them into `repair`; nothing when its
    // primitives do not map one to one or the repair cannot fix them.
    void repair_winding(const LevelData& level, std::uint32_t model, RepairedWinding& repair);
    std::vector<PvsModel> m_pvs_models;  // One per model.
    // The terrain fragments past the game's far cull this tick (GameScenery::terrain_far).
    std::vector<std::uint8_t> m_terrain_far;
    // The terrain chunk the game's records are (move_scenery); -1 every chunk.
    int m_terrain_chunk = -1;
    std::array<CameraCulling, kLayerCount> m_camera_culling{};  // This frame's counts.
    // Each model's copy in material order, for the opaque pass of the static layers (upload); a
    // model of one primitive, or one only live mobys use, is its own.
    std::vector<std::uint32_t> m_opaque;
    // Retained between the opaque rounds and the original blended passes.
    std::array<std::vector<bool>, kLayerCount> m_colour_visible;
    std::vector<Material> m_materials;  // The level's materials, then those added after.
    std::vector<renderer::TextureHandle> m_textures;  // by image
    std::vector<bool> m_motion_opaque_images;         // All texels guaranteed to have full alpha.

    // A texture the game swaps: its image (-1 none), that image's own texture, and the texture of
    // each picture it can be, by the game's number.
    struct TextureSwap {
        int image = -1;
        renderer::TextureHandle own = 0;
        std::vector<renderer::TextureHandle> variants;
    };

    std::array<TextureSwap, kTextureSwaps> m_swaps;
    renderer::TextureHandle m_white = 0;  // A white texture for materials with no image.
    std::array<std::vector<Group>, kLayerCount> m_groups;  // Each layer's drawn groups.
    // The groups a live layer does not draw this frame, kept for the frames it does (set_instances).
    std::array<std::vector<Group>, kLayerCount> m_idle;

    // build_groups' lists, by model, kept for their storage.
    struct InstanceGroup {
        std::uint32_t key = 0;                      // The group_key its instances share.
        std::vector<InstanceData> instances;        // The instances, in the order they came.
        std::vector<std::uint64_t> floating_ids;    // Floating instances' temporal ids.
        std::vector<std::array<float, 4>> spheres;  // CPU only: no extra GPU instance attributes
        std::vector<std::uint16_t> occlusion;       // Each instance's occlusion word.
    };

    std::vector<InstanceGroup> m_grouping;  // The first `used` are this call's lists.
    // Each key's list in m_grouping during a build_groups call, for a lookup by hash.
    std::unordered_map<std::uint32_t, std::size_t> m_group_of_key;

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

    MobyLayout m_moby_layout;  // The mobys' last grouping.
    // Kept when a sole joint can be folded into a matrix, so palette-only updates stay valid.
    std::vector<Instance> m_folded_moby_source;
    std::size_t m_palette_rows = 0;  // the palette texture's height now
    unsigned m_vertices = 0;         // The level's vertex buffer.
    std::size_t m_vertex_count = 0;  // The vertices in it.
    // One frame's sky draws (sky_renderer.cpp); a batch a pending pass still holds is not reused.
    struct SkyDrawBatch;
    std::vector<std::shared_ptr<SkyDrawBatch>> m_sky_draw_batches;
    // Returns a sky batch no pending pass holds, emptied, making a new one when all are held.
    std::shared_ptr<SkyDrawBatch> free_sky_batch();
    // Fills `batch` with the sky layer's draws of `shells` and the buffers and textures they read,
    // preparing each texture in `state` for `input`'s filter.
    void collect_sky_draws(
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        SkyShells shells,
        SkyDrawBatch& batch
    );
    // Adds a draw to `batch` for each primitive of sky `group` among `shells`, with its texture,
    // tint and shell.
    void add_sky_primitive_draws(
        const Group& group,
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        SkyShells shells,
        SkyDrawBatch& batch
    );
    // Draws `batch`'s shells into its target in their order, blended. The authored sky pass's
    // callback.
    void draw_sky_batch(const SkyDrawBatch& batch, renderer::RenderState& state);
    // Scratch lists of the buffers and images a layer's colour passes read (classic_colour_inputs,
    // prepare_layer_colour): the main passes', the mobys' effects' and their overlay's.
    std::vector<renderer::RasterBuffer> m_classic_geometry;
    std::vector<renderer::RasterTexture> m_classic_textures;
    std::vector<renderer::RasterBuffer> m_moby_effect_geometry;
    std::vector<renderer::RasterTexture> m_moby_effect_textures;
    std::vector<renderer::RasterBuffer> m_moby_overlay_geometry;
    std::vector<renderer::RasterTexture> m_moby_overlay_textures;
    std::vector<renderer::TextureHandle> m_classic_material_images;
    // Scratch lists of prepare_layer_colour: each group's materials, its run in them, and the
    // material slots of the group being prepared.
    std::vector<PreparedMaterialDraw> m_prepared_materials;
    std::vector<PreparedDrawGroup> m_prepared_draw_groups;
    std::vector<int> m_prepared_material_slots;
    unsigned m_positions = 0;              // the vertices' positions alone (vertex-position-stream)
    bool m_position_stream = false;        // the vertex arrays read positions from m_positions
    unsigned m_indices = 0;                // The level's index buffer.
    std::size_t m_index_buffer_words = 0;  // Including packed model-local 16-bit indices.
    // The models add_loaded_models added: each call's meshes in a chunk of buffers of their own,
    // never written again (a buffer of the level is written once, at upload, too). m_model_chunk
    // names a model's chunk (1 + its place in m_chunks), 0 the level's buffers; models past its end
    // are the level's. A chunk's vertex numbers and primitives' first indices are its own.
    std::vector<MeshBuffers> m_chunks;
    std::vector<std::uint32_t> m_model_chunk;
    // The shadow casters' compact vertex array of each chunk (the level's is m_shadow_compact).
    std::vector<Group> m_chunk_shadow_compact;

    // The sizes of the level as the scene has it (upload, add_loaded_models): what is added next
    // starts there.
    struct LevelSizes {
        std::size_t models = 0, vertices = 0, indices = 0, materials = 0, images = 0;
    };

    LevelSizes m_known;  // The sizes as the scene has them now.
    // The pictures of take_pictures(), as LevelData::image_pictures; empty after the upload.
    std::vector<renderer::pcsx2_pack::Picture> m_taken_pictures;
    // Makes the textures of the level's images from `first_image` on (m_textures), as upload and
    // add_loaded_models take them.
    void add_textures(
        const LevelData& level, std::size_t first_image, renderer::TexturePool& textures
    );
    unsigned m_palette = 0;           // RGBA32F texture, four texels per matrix
    unsigned m_lights = 0;            // RGBA8 texture, the ties' lit colours
    std::vector<float> m_light_sets;  // the level's 16 directional light sets (LevelData)
    std::array<float, 16>
        m_level_directional_lights{};  // Level defaults for Enhanced direct light.
    // The user's directional light controls (set_directional_light_controls).
    bool m_fill_light_enabled = false;
    std::optional<renderer::Vec3> m_fill_direction_override, m_fill_colour_override;
    std::array<float, 2> m_directional_intensity{1.f, 1.f};
    // The point lights (set_point_lights), the emitters (set_point_emitters), the mobys' third
    // lights (set_moby_point_lights) and how the world takes point lights.
    std::array<float, 64> m_point_lights{};
    std::vector<renderer::PointEmitter> m_point_emitters;
    std::vector<std::array<float, 8>> m_moby_point_lights;
    PointLightRules m_point_light_rules = PointLightRules::None;
    // The settings sweep's experiments (set_sweep_translucent, set_sweep_moby_blended_off,
    // set_sweep_one_triangle).
    bool m_sweep_translucent_off = false;
    bool m_sweep_translucent_unlit = false;
    bool m_sweep_translucent_full = false;
    bool m_sweep_moby_blended_off = false;
    bool m_sweep_one_triangle = false;
    // The rim light's strength and falloff, and its lift's exponent and largest gain.
    std::array<float, 2> m_gameplay_rim{0.30f, 6.46f};
    std::array<float, 2> m_gameplay_rim_lift{0.09f, 7.1f};
    std::unique_ptr<LevelLighting> m_lighting;  // The probe and early lighting; null: none.
    // Whether the hook supported early lighting when the shaders were built.
    bool m_early_capable = false;
    // Binds the hero's shadow to `shader`; nothing without enhanced rendering.
    void bind_hero_shadow(const renderer::Shader& shader) const;
    // Binds the classic light sets and the Enhanced directional lights, with the user's controls.
    void bind_light_sets(const renderer::Shader& shader) const;
    // Binds whether the shadows share the atlas, and its five rectangles when they do.
    void bind_shadow_atlas(const renderer::Shader& shader) const;
    // Binds the sun's cascades, their maps and the fill shadow for `camera`, with `filter`;
    // nothing without enhanced rendering.
    void bind_sun_shadow(
        const renderer::Shader& shader,
        const renderer::Camera& camera,
        renderer::ShadowFilter filter = renderer::ShadowFilter::Soft
    ) const;
    // Returns a bit per sun cascade that reads its own scrolling map instead of the shared one.
    [[nodiscard]] int separate_sun_maps() const;
    // Returns the depth texture sun cascade `cascade` reads: its scrolling map, else the atlas,
    // else its own map; 0 when it has none.
    [[nodiscard]] unsigned sun_cascade_texture(unsigned cascade) const;
    // Binds the frame's cloud shadows: off unless `world_view` and the sun is ready and shining
    // down.
    void bind_cloud_shadows(
        const renderer::Shader& shader, const renderer::FrameInput& input, bool world_view
    ) const;
    std::array<float, 4> m_fog_colour{0, 0, 0, 0};        // w = 1: fog on
    std::array<float, 4> m_fog_params{0, 255, 255, 255};  // slope, offset, lower, upper clamp

    struct FogUniforms {
        std::array<float, 4> colour;
        std::array<float, 4> params;
    };

    std::optional<FogUniforms> m_review_fog;
    // The selected fog feeds both mesh draws and the volumetric transport pass.
    [[nodiscard]] FogUniforms visible_fog() const;
    // The joint palettes as the texture holds them, padded with zeros to whole rows.
    std::vector<JointColumns> m_palette_data;
    // The colour shaders: the main mesh shader, its probe fallback (alpha, solid), its early-lit
    // forms, the batched opaque colour, and the static layers' translucent passes.
    renderer::Shader m_mesh;
    renderer::Shader m_probe_fallback, m_probe_fallback_solid;
    renderer::Shader m_early_mesh, m_early_solid;
    renderer::Shader m_colour_opaque, m_early_colour_opaque, m_static_translucent,
        m_static_translucent_full, m_static_translucent_early;
    // Static solid, static alpha-tested, then opaque mobys (optional skinning).
    std::array<renderer::Shader, 3> m_colour_specialised, m_early_colour_specialised;
    // The forms for the game's own light alone, in kGameLightSlots' order (game_light_shader).
    std::array<renderer::Shader, kGameLightSlots.size()> m_game_light;
    // mesh.frag's opaque path alone, without discard (the static layers' opaque pass; draw_layer).
    renderer::Shader m_solid;
    // The probe coverage view's colour shaders (OPENRAC_PROBE_COVERAGE), alpha and solid.
    renderer::Shader m_coverage, m_coverage_solid;
    // The mobys' blended passes with the cheaper probe light (probe-fast-blended).
    renderer::Shader m_mesh_fast;
    // The depth prepass shaders (alpha, solid), and its rigid forms with and without normals.
    renderer::Shader m_depth, m_depth_solid;
    std::array<renderer::Shader, 2> m_rigid_depth, m_rigid_surface_depth;
    // Builds the rigid depth prepass programs from the hook's vertex shader. True when the hook has
    // none; false, with `error`, when one fails, with none of them kept.
    bool make_rigid_depth_programs(std::string& error);
    // Frees the rigid depth prepass programs, including any made before a later one failed.
    void release_rigid_depth_programs();
    renderer::Shader m_surface_depth;        // Smooth-normal prepass with alpha testing.
    renderer::Shader m_surface_depth_solid;  // Smooth-normal prepass for opaque static geometry.
    renderer::Shader m_sky;                  // The sky shells' shader.
    // The hero's own shadow map, used when there is no atlas.
    std::unique_ptr<renderer::FrameBuffer> m_hero_map;
    // The shadow depth shaders (alpha, solid): for separate maps, for the atlas, and their dry
    // forms (alpha, solid) without the water deformation.
    renderer::Shader m_hero_depth, m_shadow_solid;
    renderer::Shader m_atlas_depth, m_atlas_solid;
    std::array<renderer::Shader, 2> m_dry_shadow, m_dry_atlas;
    // Builds the dry shadow programs for the atlas or the separate maps, keeping any already
    // built. False, with `error`, when one fails.
    bool make_dry_shadow_programs(bool atlas, std::string& error);
    std::unique_ptr<renderer::FrameBuffer> m_shadow_atlas;  // The shared shadow atlas.
    bool m_shadow_atlas_active = false;  // True when the shadows draw into the atlas.
    ShadowAtlasLayout m_shadow_layout;   // Its size and rectangles at the shadow quality.
    // The atlas views' matrices: the sun's cascades, then the hero's.
    std::array<renderer::Mat4, 5> m_shadow_view_projection;
    // The sun cascades' static casters, in the atlas's layout, kept between frames, and what each
    // cascade's rectangle was drawn for (shadow-static-cache, R-18).
    std::unique_ptr<renderer::FrameBuffer> m_static_shadow;
    std::array<StaticShadowKey, kSunCascades> m_static_keys{};
    bool m_static_cache_far_only = false;
    FarTerrainCache m_far_terrain_cache;
    std::array<std::uint64_t, 3> m_static_cache_pack_versions{};
    // Bumped whenever the static layers' instances change (an upload, set_instances of one).
    std::uint64_t m_static_generation = 1;

    // One sun cascade's scrolling cache: the static casters kept as the camera moves, redrawn
    // only in the strips it exposes, then combined with the moving casters.
    struct ScrollingShadow {
        ShadowScrollGrid grid;                           // Where the cache sits in the world.
        ShadowScrollUpdate update;                       // This frame's strips to redraw.
        std::unique_ptr<renderer::FrameBuffer> statics;  // The cached static depth.
        unsigned combined = 0;                           // Static and moving depth together.
        bool active = false;                             // True when the cascade reads it.
    };

    std::array<ScrollingShadow, kSunCascades> m_scroll_shadows;  // One per cascade.
    bool m_scroll_requested = false;  // True when this frame asked for scrolling caches.

    // One queued shadow caster draw.
    struct ShadowDraw {
        unsigned vao;                      // The vertex array.
        int instances;                     // The instance count.
        renderer::GpuInstanceBatch batch;  // The GPU-culled instances, if any.
        std::uint32_t first, count;        // The index range.
        bool solid, skinning;              // Solid shader; skinned mesh.
        bool floats_on_water;              // Drawn with the water deformation.
        Layer layer;                       // Selects camera-dependent mesh morphing.
        int material, view;                // Its material and atlas view (-1 none).
        std::uint32_t buffers;             // Its mesh buffers (0 the level's).
    };

    // The queued draws in three buckets: solid, alpha-tested, and alpha-tested skinned.
    std::array<std::vector<ShadowDraw>, 3> m_shadow_draws;
    std::vector<renderer::GpuIndexRange> m_shadow_ranges;  // A scratch list of index ranges.
    // The state one draw_shadow_map call shares between its steps (shadow_casters.cpp).
    struct ShadowMapPass;
    // One group's draws into a shadow map: its instances after culling (shadow_casters.cpp).
    struct ShadowGroupDraw;
    // Sets `pass`'s sides, caster volume and GPU culling view from its map.
    void cull_shadow_map(ShadowMapPass& pass) const;
    // True when a box from `low` to `high` lies outside the casters `pass`'s map needs: the
    // cascade's caster volume when it has one, else the map's sides.
    static bool outside_casters(
        const ShadowMapPass& pass, const renderer::Vec3& low, const renderer::Vec3& high
    );
    // Uses the separate-map program for `solid`, `skinning` and `dry` (no water deformation),
    // setting its uniforms only when the program or the skinning flag changes.
    void use_shadow_program(ShadowMapPass& pass, bool solid, bool skinning, bool dry);
    // Uses the atlas program for `draw` and `dry`, and selects its view.
    void use_atlas_program(ShadowMapPass& pass, const ShadowDraw& draw, bool dry);
    // Binds the texture and colour of `draw`'s material for the alpha-tested program.
    void bind_shadow_material(const ShadowMapPass& pass, const ShadowDraw& draw);
    // Draws one queued or direct command: binds its program, deformation, texture and material,
    // then draws it whole or as the GPU-culled `ranges`.
    void submit_shadow_draw(
        ShadowMapPass& pass,
        const ShadowDraw& draw,
        std::span<const renderer::GpuIndexRange> ranges = {}
    );
    // Draws `draw` with the program bound: whole, or as the GPU-culled `ranges`, which may be
    // of other groups with the same buffers.
    void draw_shadow_command(
        ShadowMapPass& pass, const ShadowDraw& draw, std::span<const renderer::GpuIndexRange> ranges
    );
    // Draws `bucket`'s commands from `at` to `end`: a lone one as it is, a run as its ranges in
    // one call.
    void submit_shadow_run(
        ShadowMapPass& pass, const std::vector<ShadowDraw>& bucket, std::size_t at, std::size_t end
    );
    // True when `pass`'s map takes primitive `pi` of `model`, drawn for `draw`: not metal,
    // blended or mostly transparent, and wanted by the map's casters pass.
    [[nodiscard]] bool primitive_casts(
        const ShadowMapPass& pass, const ShadowGroupDraw& draw, std::uint32_t model, std::size_t pi
    ) const;
    // True when `next` shares every state of `command` but its index range and its instance
    // group, so the two merge.
    static bool same_draw_state(const ShadowDraw& command, const ShadowDraw& next);
    // Returns one past the run of commands from `at` in `bucket`, drawn in one call: only
    // GPU-culled commands merge, with geometry culling on.
    static std::size_t shadow_run_end(const std::vector<ShadowDraw>& bucket, std::size_t at);
    // Draws every queued command, bucket by bucket (opaque, unskinned alpha, skinned alpha),
    // merging runs of commands that differ only in their index range and instance group, and
    // empties them. The alpha-tested commands of a view are put in material order first.
    void flush_shadow_buckets(ShadowMapPass& pass);
    // True when `pass`'s map takes nothing from `layer`: the hero's map holds the mobys alone,
    // the static shadow cache the static layers, the atlas over it the mobys.
    static bool shadow_layer_skipped(const ShadowMapPass& pass, std::size_t layer);
    // Culls and draws or queues each group of `layer` into `pass`'s map.
    void draw_shadow_layer(ShadowMapPass& pass, std::size_t layer);
    // True when `pass`'s map takes `draw`'s group: the right caster for the map, not blended,
    // with the coverage its casters pass needs.
    [[nodiscard]] bool shadow_group_wanted(
        const ShadowMapPass& pass, const ShadowGroupDraw& draw
    ) const;
    // Culls `draw`'s group by the map and its instances on the GPU or here, counting for the
    // report; false when nothing of it is left to draw.
    bool cull_shadow_group(ShadowMapPass& pass, ShadowGroupDraw& draw);
    // Culls `draw`'s instances one by one into a compact copy; false when none survives.
    bool cull_shadow_instances(ShadowMapPass& pass, ShadowGroupDraw& draw);
    // Draws or queues `draw`'s group: a static one from its prepared lists, a moby by its
    // primitives.
    void draw_shadow_group(ShadowMapPass& pass, const ShadowGroupDraw& draw);
    // Draws or queues `range` of `draw`'s group, counting it for the report.
    void queue_shadow_draw(
        ShadowMapPass& pass, const ShadowGroupDraw& draw, const ShadowDrawRange& range
    );
    // Draws a static group from its prepared ranges, or its chunks culled one by one.
    void draw_static_shadow_group(ShadowMapPass& pass, const ShadowGroupDraw& draw);
    // True when `draw`'s chunks are each tested against the map's sides (`solid` for the solid
    // program).
    [[nodiscard]] bool shadow_geometry_culled(
        const ShadowMapPass& pass, const ShadowGroupDraw& draw, bool solid
    ) const;
    // Draws `draw`'s chunks that reach the map, joined into runs.
    void draw_culled_shadow_geometry(ShadowMapPass& pass, const ShadowGroupDraw& draw, bool solid);
    // Counts `count` indices tested and, when `bounds` lie outside the map's sides, rejected;
    // true for a rejected chunk.
    bool count_culled_chunk(
        const ShadowMapPass& pass, std::uint32_t count, const CasterBounds& bounds
    );
    // Draws a group's primitives: opaque ones in runs, alpha-tested ones each on its own.
    void draw_shadow_primitives(ShadowMapPass& pass, const ShadowGroupDraw& draw);
    // The hero's (or the ship's hull's) shadow projection, and the hero's centre.
    renderer::Mat4 m_hero_matrix = renderer::identity();
    std::optional<renderer::Vec3> m_hero_centre;
    std::optional<renderer::Vec3> m_gravity_centre;
    renderer::Vec3 m_hero_shadow_up{0, 0, 1};
    // The ship's hull sphere among this frame's mobys, if any.
    std::optional<std::array<float, 4>> m_ship_shadow_sphere;
    // The hero's anchor instance this frame, which the wetness follows.
    std::optional<Instance> m_wetness_hero;
    // The hero's shadow switched on, drawn this frame, and the hero off the ground.
    bool m_hero_enabled = false, m_hero_ready = false, m_hero_airborne = false;
    ShadowTransition m_hero_transition;  // Shared ease-out for projection and overlap darkening.
    // The airborne state last logged, so a change is logged once.
    std::optional<bool> m_hero_logged_airborne;
    // The sun cascades' own maps, used when there is no atlas.
    std::array<std::unique_ptr<renderer::FrameBuffer>, kSunCascades> m_sun_maps;
    SunCascades m_sun_cascades;  // This frame's cascades.

    // shadow-far-alternate: the far cascades as the atlas last drew them, and what they were drawn
    // for. A frame after one that drew a cascade keeps it while its receivers fit inside it.
    struct DrawnCascades {
        SunCascades cascades;
        // The cascades the atlas holds as drawn, one bit each: the last frame's, or with
        // shadow-far-quarter also older ones kept since.
        unsigned fresh = 0;
        bool separate_hero = false;    // The hero's shadow had its own map then.
        std::uint64_t generation = 0;  // m_static_generation then.
        int atlas_size = 0;            // The atlas's side then.
    };

    // The steps of the scene's upload, release and colour functions (level_renderer.cpp).
    // A layer's colour pass as classic_colour_inputs gathers what it reads.
    struct ClassicInputsPass {
        Layer layer;                         // The layer drawn.
        const renderer::RenderState& state;  // The frame's state; its depth_prepass flag.
        const renderer::GpuCullView& view;   // The camera's culling.
        bool inspection;                     // Whether an inspection view draws it.
        bool authored;                       // Whether enhanced materials draw it.
    };

    // Adds what `group` of a pass's layer reads to the classic lists: its repaired winding, its
    // visible instance streams, the terrain's compact indices, and its materials' images.
    void add_classic_group_inputs(const ClassicInputsPass& pass, const Group& group);
    // Adds the instance streams a CPU-culled `group` draws from; false when neither its camera
    // nor its PVS list reaches it, so it draws nothing.
    bool add_classic_instance_buffers(
        const ClassicInputsPass& pass, const Group& group, const ClassicMaterials& materials
    );
    // Adds the image of each of `group`'s materials the pass samples.
    void add_classic_material_images(
        const ClassicInputsPass& pass, const Group& group, const ClassicMaterials& materials
    );
    // Sorts the classic lists, each buffer and image once, then adds the textures every draw of
    // `layer` samples.
    void finish_classic_inputs(Layer layer, renderer::RenderState& state);

    // The steps of release(), in order.
    // Frees the sun's cascade maps, the compacted shadow instances, the hero's map, the shadow
    // atlas and the static shadow, and their shaders.
    void release_sun_shadows();
    // Frees the scrolling shadows and empties the shadow draw lists and the hero's shadow state.
    void release_shadow_lists();
    // Frees the lighting, the rigid depth programs, the joint palette and every group's buffers.
    void release_groups();
    // Frees the level's vertex and index buffers, the chunks of models loaded after it and its
    // light colour texture.
    void release_level_buffers();
    // Frees the colour, coverage and depth shaders.
    void release_colour_shaders();
    // Empties the culling state and frees the PVS models' and repaired windings' buffers; nothing
    // is left to choose scenery from.
    void release_culling();

    // The steps of add_loaded_models.
    // The chunk the models loaded since the upload go into: their indices in its own numbering,
    // its first vertex in the level, and its number (0 without buffers).
    struct LoadedChunk {
        const std::vector<std::uint32_t>& indices;
        std::size_t first_vertex;
        std::uint32_t number;
    };

    // Adds the materials loaded since the upload and their textures, made now with texture-prepare
    // on.
    void add_loaded_materials(const LevelData& level, renderer::TexturePool& textures);
    // Writes the chunk's vertex, position and index buffers for the vertices of `level` from
    // `first_vertex` on; returns its number, 0 when there are no new vertices.
    std::uint32_t upload_loaded_chunk(
        const LevelData& level, std::size_t first_vertex, const std::vector<std::uint32_t>& indices
    );
    // Adds loaded model `added` of `chunk` with the per-model tables upload keeps: its opaque copy
    // is itself, and its shadow and prepass tables.
    void add_loaded_model(const LevelData& level, Model&& added, const LoadedChunk& chunk);
    // Records the material slots `primitives` of model `model` use, and whether any is cutout or
    // metal.
    void add_classic_materials(std::uint32_t model, const std::vector<Primitive>& primitives);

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

    // A compact vertex array and instance buffer of a group, made on first use.
    struct CompactBuffers {
        unsigned& vao;        // The vertex array; 0 before it is made.
        unsigned& instances;  // The instance buffer.
    };

    // Readies the frame for `layer`'s draw (deformation, wetness, transport, shadows); false for
    // the sky, which draws here in its own plan.
    bool prepare_layer_frame(
        Layer layer, const renderer::FrameInput& input, renderer::RenderState& state
    );
    // The camera, planes and PVS mask `layer` is culled with this pass.
    LayerCulling layer_culling(Layer layer, const renderer::FrameInput& input);
    // Decides whether `cull`'s layer reuses its last visibility (`reuse_camera`, before the GPU
    // cache is asked), starts fresh visibility otherwise, and sets up the GPU culling view.
    void prepare_camera_visibility(
        LayerCulling& cull, const renderer::RenderState& state, bool reuse_camera
    );
    // Tests group `i` of `cull`'s layer against the camera and the PVS and counts what survives.
    void cull_group(LayerCulling& cull, std::size_t i);
    // Whether `group`'s bounds lie wholly outside `cull`'s camera.
    bool group_outside(const LayerCulling& cull, const Group& group) const;
    // Counts `group` on the GPU path, which culls a visible group per instance.
    void cull_group_on_gpu(LayerCulling& cull, Group& group, bool visible);
    // Keeps `group`'s PVS survivors current on the CPU path.
    void update_pvs_survivors(const LayerCulling& cull, Group& group);
    // Rebuilds `group`'s camera survivors when the clip matrix or the PVS list changed.
    void update_camera_survivors(const LayerCulling& cull, Group& group);
    // Writes `survivors`, `count` of `group`'s instances, into `compact` when some instances
    // survive and some do not.
    void fill_compact_group(
        const Group& group,
        int count,
        CompactBuffers compact,
        const std::vector<InstanceData>& survivors
    );
    // Prepares a culled layer's colour, declares its reads and draws it.
    void draw_culled_layer(const LayerDrawPass& pass, const LayerCulling& cull);
    // Prepares a layer's colour, the mobys' timed on their own.
    PreparedLayerColour prepare_colour_timed(const LayerColourDraw& draw);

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
        Group& group;                                    // The group.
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

    // The masks of the moby steps the round `draw` draws.
    MobyPassMasks moby_pass_masks(const LayerColourDraw& draw) const;
    // Adds moby step `step`, bit `bit`, to `masks`; `skip_non_glow` when glow steps draw only the
    // glow.
    static void add_moby_step(
        MobyPassMasks& masks, const MobyPassStep& step, unsigned bit, bool skip_non_glow
    );
    // The steps a visible moby `group` draws by its blend mode.
    static unsigned moby_group_passes(const MobyPassMasks& masks, const Group& group);
    // Gathers group `i`'s material passes, streams and images for the round.
    void prepare_group_colour(ColourRound& round, std::size_t i);
    // Whether `group` draws sorted faces with these passes.
    static bool group_sorts_faces(
        const ColourRound& round, const Group& group, unsigned opaque_passes, unsigned blended_pass
    );
    // Gathers a group's material slots, then its streams and its materials' images.
    void finish_group_colour(ColourRound& round, GroupColour& colour);
    // Gathers the material slots of a group's primitives that draw this round.
    void gather_group_slots(ColourRound& round, GroupColour& colour);
    // Gathers the slots of terrain model `model`'s compact stream for `passes`, and the stream.
    void gather_compact_slots(
        ColourRound& round, GroupColour& colour, std::uint32_t model, unsigned passes
    );
    // Adds the passes of `passes` each of `primitives` draws to the group, and its material slot;
    // with `filter_terrain` the terrain primitives the PVS hides are skipped.
    void gather_material_slots(
        ColourRound& round,
        GroupColour& colour,
        std::span<const Primitive> primitives,
        unsigned passes,
        bool filter_terrain = false
    );
    // The passes of `passes` that `primitive` of `group` draws.
    unsigned primitive_passes(
        const ColourRound& round, const Group& group, const Primitive& primitive, unsigned passes
    ) const;
    // Adds the vertex, index and instance streams a group's passes read.
    void gather_group_streams(const ColourRound& round, GroupColour& colour);
    // Adds a group's mesh streams to `inputs`, its repaired winding when `winding`, and its camera
    // and PVS (`broad`) instance lists.
    void gather_group_geometry(
        GroupColour& colour,
        std::vector<renderer::RasterBuffer>& inputs,
        bool camera,
        bool broad,
        bool winding
    );
    // Prepares the images of each of a group's material slots.
    void prepare_group_materials(const ColourRound& round, const GroupColour& colour);
    // `geometry` and `textures` sorted, each once, with the textures every colour pass reads.
    renderer::RasterInputs finish_colour_inputs(
        std::vector<renderer::RasterBuffer>& geometry,
        std::vector<renderer::RasterTexture>& textures,
        bool mobys,
        const renderer::RenderState& state
    ) const;

    // The steps of upload, in order.
    // Builds every scene shader from its recipe, and the rigid prepass programs when it can; false,
    // with `error` set, when a scene shader cannot be built.
    bool build_scene_shaders(std::string& error);
    // The scene shaders, in the order of their recipes' slots (scene_shader_recipes).
    std::array<renderer::Shader*, kSceneShaderSlots> shader_destinations();
    // Keeps the level's models, its animated scenery and spins, and each scenery layer's loaded
    // instances with their draw distances and centres.
    void keep_scenery(const LevelData& level);
    // Keeps the shrubs' billboards and, for those that have one, their colour: the average of
    // their 24 lit colours.
    void prepare_shrub_colours(const LevelData& level);
    void prepare_shrub_lod_shapes(const LevelData& level);
    // Marks the primitives that have a glow packet's vertex; the mobys' glow pass leaves out the
    // others.
    void mark_glow_primitives(const LevelData& level);
    // Keeps the level's materials and light sets, and its directional lights from them.
    void keep_level_lights(const LevelData& level);
    // Adds the white texture, the level's textures and the pictures of its swapped ones to
    // `textures`.
    void add_level_textures(const LevelData& level, renderer::TexturePool& textures);
    // Records each model's distinct material slots, and whether any is cutout or metal.
    void prepare_classic_materials();
    void prepare_tie_lods(const LevelData& level, std::vector<std::uint32_t>& indices);
    void prepare_terrain_lods(const LevelData& level, std::vector<std::uint32_t>& indices);
    // Adds a copy sorted by material of each static model of two or more primitives, its indices
    // after `indices`.
    void add_sorted_copies(const LevelData& level, std::vector<std::uint32_t>& indices);
    // Copies the glow primitives' triangles that have a glow vertex after the rest of `indices`.
    void add_glow_copies(const LevelData& level, std::vector<std::uint32_t>& indices);
    // Keeps `indices` and records, per primitive, whether every vertex is opaque enough to cast a
    // solid shadow.
    void mark_solid_primitives(const LevelData& level, const std::vector<std::uint32_t>& indices);
    // Records each static model's prepass passes and shadow ranges.
    void prepare_static_shadow_ranges();
    // Makes the static models' shadow geometry, with enhanced rendering and the plain dry shadow
    // shader.
    void prepare_static_shadow_geometry(
        const LevelData& level, const std::vector<std::uint32_t>& indices
    );
    // Writes the level's vertex, packed position and index buffers.
    void upload_level_buffers(const LevelData& level, const std::vector<std::uint32_t>& indices);
    // Keeps the relighting data and uploads the level's light colours to their texture.
    void upload_light_colours(const LevelData& level);
    // Builds every layer's groups, loads the lighting's probe bake and, with texture-prepare on,
    // makes the materials' textures; then records the level's sizes.
    void finish_upload(const LevelData& level, renderer::TexturePool& textures);
    // Empties the colour inputs and prepared bindings of the last round.
    void clear_colour_inputs();
    // Records the sizes of the level the scene now holds, which add_loaded_models checks.
    void remember_level_sizes(const LevelData& level);

    // The steps of draw_visible_layer, in order.
    // The state one draw_visible_layer call shares between its steps.
    struct VisibleLayer;
    // One step of draw_visible_layer: a moby step, or a static layer's pass.
    struct VisibleStep;
    // One group drawn in a step, and the run of primitives being joined.
    struct VisibleGroup;
    // The bindings that pick one run's material.
    struct RunMaterial;
    // The options that choose a colour step's shader.
    struct ColourShaderFlags;
    // How a step starts: drawn, skipped, or the end of the layer's steps.
    enum class StepStart {
        Draw,
        Skip,
        Stop
    };
    // Turns on the layer's clip planes, depth range and textures, and the passes' GL state.
    void begin_visible_layer(VisibleLayer& drawn) const;
    // Makes `shader` current with the frame's uniforms.
    void use_visible_shader(
        const VisibleLayer& drawn, const renderer::Shader& shader, bool depth_matched, bool prepared
    );
    // The depth prepass's uniforms: the view, skinning and texture units.
    static void bind_prepass_uniforms(const VisibleLayer& drawn, const renderer::Shader& shader);
    // The ambient visibility uniforms, and its texture on unit 11 when there is one.
    static void bind_ambient_visibility(
        const renderer::RenderState& state, const renderer::Shader& shader
    );
    // The lighting switch, skinning, light sets and point lights' uniforms.
    void bind_visible_lights(const VisibleLayer& drawn, const renderer::Shader& shader);

    // Returns the shader's point_lit mode for `layer` (mesh.vert).
    int world_point_lit(Layer layer) const;
    // The registered lighting's, the shadows', the fog's and the passes' uniforms.
    void bind_visible_lighting(
        const VisibleLayer& drawn, const renderer::Shader& shader, bool depth_matched
    );
    // Sets up `step` from its pass, and says whether it draws.
    StepStart start_visible_step(const VisibleLayer& drawn, VisibleStep& step) const;
    // Draws one step: its timing, program and state, then its groups.
    void run_visible_step(VisibleLayer& drawn, VisibleStep& step);
    // Names and starts the step's GPU timing.
    static void time_visible_step(const VisibleLayer& drawn, VisibleStep& step);
    // The program `step` draws with, the rigid depth program included.
    const renderer::Shader* select_step_shader(const VisibleLayer& drawn, VisibleStep& step) const;
    // The colour shader `step` draws with, after the baked probe fallback.
    const renderer::Shader* choose_colour_shader(
        const VisibleLayer& drawn, VisibleStep& step
    ) const;
    // The colour shader `flags` pick for `step`, before the baked probe fallback.
    const renderer::Shader* game_light_shader(const renderer::Shader* full) const;
    const renderer::Shader* pick_colour_shader(
        const VisibleLayer& drawn, const VisibleStep& step, const ColourShaderFlags& flags
    ) const;
    // The depth prepass's shader.
    const renderer::Shader* depth_shader(const renderer::RenderState& state, bool solid) const;
    // The opaque colour shader reading the early lighting, else the one lighting each fragment.
    const renderer::Shader* colour_or_early_shader(bool early, bool solid) const;
    // Binds `wanted` when the program differs or was set up for another pass.
    void bind_step_program(VisibleLayer& drawn, VisibleStep& step, const renderer::Shader& wanted);
    // The step's depth test, blending and pass uniforms on the bound program.
    void set_step_state(const VisibleLayer& drawn, VisibleStep& step) const;
    // Records a prepared step through the colour graph with its declared inputs.
    void record_visible_step(VisibleLayer& drawn, VisibleStep& step);
    // The inputs a prepared step declares.
    static const renderer::RasterInputs& step_colour_inputs(
        const PreparedLayerColour& prepared, const VisibleStep& step
    );
    // Draws each group `step` takes.
    void draw_step_groups(VisibleLayer& drawn, VisibleStep& step);
    // Draws group `gi` when `step` takes it.
    void draw_visible_group(VisibleLayer& drawn, VisibleStep& step, std::size_t gi);
    // Whether `step` draws the group; sets its list and instance count.
    bool admits_visible_group(
        VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
    ) const;
    // Whether the rigid prepass draws `g`; counts the groups it skips.
    bool rigid_group_covered(VisibleLayer& drawn, const VisibleStep& step, const Group& g) const;
    // Switches to the group's depth program in the rigid prepass, and binds its deformation.
    void use_group_program(VisibleLayer& drawn, VisibleStep& step, const VisibleGroup& group);
    // The group's colour writes, blend, uniforms and vertex array.
    void set_group_uniforms(
        const VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
    ) const;
    // The vertex array of the list the group draws.
    static unsigned group_vao(const VisibleGroup& group);
    // The group's GPU-culled batch.
    renderer::GpuInstanceBatch group_batch(const VisibleLayer& drawn, VisibleGroup& group);
    // Draws the group's primitives that `step` takes, in runs.
    void draw_group_runs(VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group);
    // The primitives the group draws, binding a compact stream's index buffer.
    const std::vector<Primitive>* group_primitives(
        VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
    );
    // Adds `p` to the group's run when `step` draws it.
    void add_run_primitive(
        VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group, const Primitive& p
    );
    // Whether `step` draws `p` of the group.
    bool step_draws_primitive(
        VisibleLayer& drawn, const VisibleStep& step, const VisibleGroup& group, const Primitive& p
    ) const;
    // Whether glass stays out of `step`.
    static bool glass_outside_step(const VisibleLayer& drawn, const VisibleStep& step);
    // Draws the group's run, if any, with its material bound, then empties it.
    void flush_run(VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group);
    // The prepared bindings of the group's run material; throws when there are none.
    const PreparedMaterialDraw* prepared_run_material(
        const VisibleLayer& drawn, const VisibleGroup& group
    ) const;
    // The run's material variant.
    std::uint64_t run_variant(
        const VisibleGroup& group, const PreparedMaterialDraw* prepared, bool enhanced
    ) const;
    // The run's material, resolved.
    const Material& resolve_run_material(const VisibleGroup& group, const RunMaterial& run) const;
    // Whether the run is glass in the metal step.
    bool run_glass(
        const VisibleStep& step, const VisibleGroup& group, const RunMaterial& run
    ) const;
    // Binds the run's material where it changed.
    void bind_run_material(
        VisibleLayer& drawn,
        const VisibleStep& step,
        const VisibleGroup& group,
        const RunMaterial& run
    );
    // The run material's authored properties and emission.
    void bind_run_emission(
        VisibleLayer& drawn,
        const VisibleStep& step,
        const VisibleGroup& group,
        const RunMaterial& run,
        const Material& m
    );
    // Binds the run material's colour image and its colours.
    static void bind_run_texture(
        VisibleLayer& drawn,
        const RunMaterial& run,
        const Material& m,
        renderer::TextureHandle texture
    );
    // Submits the run, its back faces first where sorted, and counts the draws.
    void draw_run(VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group, bool glass);
    // Draws a moby run's extra surface layers.
    void draw_run_layers(VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group);
    // Submits indices for the group's instances.
    void submit_run(
        VisibleLayer& drawn,
        const VisibleGroup& group,
        std::uint32_t first,
        std::uint32_t count,
        int short_base = -1
    );
    // Restores the layer's GL state and publishes its profile and gauges.
    void finish_visible_layer(VisibleLayer& drawn) const;
    // The layer's culling and prepass counts, as stats gauges.
    static void publish_visible_gauges(const VisibleLayer& drawn);

    DrawnCascades m_drawn_cascades;  // What the atlas last drew.
    // Exact state of the dynamic casters in the near map. Static changes invalidate the
    // existing cascade generation, while changing deformation/texture state disables reuse.
    std::vector<std::uint32_t> m_near_shadow_state, m_shadow_caster_scratch;
    std::array<float, 4> m_near_shadow_morph_depth{};
    std::array<float, 2> m_near_shadow_morph_scale{};
    std::array<std::uint64_t, 3> m_near_shadow_pack_versions{};
    bool m_near_shadow_sources_static = false, m_near_shadow_state_valid = false;
    bool collect_shadow_caster_state(const SunCascades::CasterVolume& volume);
    void keep_unchanged_near_shadow(bool atlas_compatible);

    struct FarShadowState {
        std::vector<std::uint32_t> casters;
        std::array<float, 4> morph_depth{};
        std::array<float, 2> morph_scale{};
        std::array<std::uint64_t, 3> pack_versions{};
        bool valid = false;
    };

    std::array<FarShadowState, kSunCascades - 1> m_far_shadow_states;
    void keep_unchanged_far_shadows(bool atlas_compatible);
    unsigned m_kept_cascades = 0;   // the cascades this frame keeps from the last, one bit each
    unsigned m_far_phase = 0;       // shadow-far-quarter: which far cascade this frame draws
    renderer::Camera m_sun_camera;  // View whose splits produced the current shadow maps.
    bool m_culling_lines_failed = false;  // Retry failed diagnostic shaders after scene release.
    std::unique_ptr<renderer::DebugLines>
        m_culling_lines;  // Allocated only for inspection; the scene retains move ownership.
    // The sun's shadows switched on, and drawn this frame.
    bool m_sun_enabled = false, m_sun_ready = false;
    bool m_space_shadows = false;
    renderer::DirectionalShadowCascades m_shadow_cascades;
    unsigned m_fill_shadow_count = 0;
    bool m_ship_fill_ready = false;
    std::array<float, kSunCascades> m_fill_shadow_ends{};
    float m_fill_shadow_near = 0;
    renderer::Vec3 m_fill_direction{};

    unsigned world_shadow_count() const {
        return static_cast<unsigned>(m_shadow_cascades.main) + m_fill_shadow_count;
    }

    bool standard_sun_cascades() const {
        return !m_space_shadows && m_shadow_cascades.main == renderer::kDirectionalCascadeSlots;
    }
};

// One layer of a LevelScene, as a bucket of the renderer.
class LayerRenderer : public renderer::BucketRenderer {
public:
    // Draws `layer` of `scene`, which outlives it; for the sky layer, its `sky_shells`.
    LayerRenderer(LevelScene& scene, Layer layer, SkyShells sky_shells = SkyShells::All);

    void render(const renderer::FrameInput& input, renderer::RenderState& state) override;
    [[nodiscard]] Result<void> record_colour(
        const renderer::FrameInput& input, renderer::RenderState& state
    ) override;

    [[nodiscard]] renderer::AoLighting ao_lighting() const override {
        return m_scene.ao_lighting();
    }

    void render_depth(const renderer::FrameInput& input, renderer::RenderState& state) override;

    [[nodiscard]] bool batches_opaque_colour() const override {
        return m_layer != Layer::Sky && m_scene.batches_opaque_colour();
    }

    [[nodiscard]] bool opaque_colour_barrier() const override {
        return m_scene.colour_blend_barrier(m_layer);
    }

    [[nodiscard]] bool prepares_own_opaque_colour() const override;

    [[nodiscard]] bool prepares_colour_chain() const override;

    [[nodiscard]] std::span<const unsigned> opaque_colour_buffers(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const override {
        return m_scene.opaque_colour_buffers(input, state);
    }

    void render_opaque_colour(
        unsigned phase, const renderer::FrameInput& input, renderer::RenderState& state
    ) override {
        state.opaque_colour_phase = static_cast<int>(phase);
        m_scene.draw_layer(m_layer, input, state);
        state.opaque_colour_phase = -1;
    }

    [[nodiscard]] bool enhanced_lighting_available() const override {
        return m_scene.level_lighting() != nullptr;
    }

    [[nodiscard]] bool needs_early_lighting(const renderer::FrameInput& input) const override {
        return m_layer == Layer::Terrain && m_scene.needs_early_lighting(input);
    }

    // Shadow callbacks retain their captures until the shared lighting plan executes.
    [[nodiscard]] bool prepares_surface_chain(
        const renderer::FrameInput&, const renderer::RenderState&
    ) const override {
        return renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFrameReuse);
    }

    void render_early_lighting(
        const renderer::SurfaceLightingInputs& surface,
        const renderer::FrameInput& input,
        renderer::RenderState& state
    ) override {
        m_scene.render_early_lighting(surface, input, state);
    }

    [[nodiscard]] bool owns_gpu_timing() const override { return true; }

private:
    LevelScene& m_scene;     // The scene drawn; not owned.
    Layer m_layer;           // The layer drawn.
    SkyShells m_sky_shells;  // The sky's shells drawn, for the sky layer.
};

}  // namespace openrac::scene
