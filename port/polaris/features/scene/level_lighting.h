// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level renderer's lighting hook: what a LevelScene asks of the lighting that is not its own,
// the enhanced renderer's probe lighting and early lighting (polaris/enhanced/viewer/scene_lighting.h).
// The scene owns the interface and calls it from its passes; whoever makes a LevelScene registers
// one (LevelScene::set_level_lighting), so the scene never includes polaris/enhanced/
// (CODING_CONVENTIONS.md, section 18).
//
// A scene with none registered lights as the game does: its shaders are built without the probe
// GLSL, as when enhanced rendering is unavailable, and it reports no probe data, so neither the
// probes, the early lighting nor the shadows that need them are drawn.

#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/features/scene/level.h"

namespace openrac::scene {
class LevelScene;

// The probe and early lighting of a level, as the level renderer calls it. Created, used and
// released on the thread that holds the graphics context.
class LevelLighting {
public:
    LevelLighting() = default;
    virtual ~LevelLighting() = default;
    LevelLighting(const LevelLighting&) = delete;
    LevelLighting& operator=(const LevelLighting&) = delete;

    // ---- Shaders ----

    // Returns the scene's mesh fragment shader `source` with the lighting's GLSL put in.
    [[nodiscard]] virtual std::string mesh_fragment(std::string source) const = 0;

    // Enhanced surface history uses the already submitted hero pose and joint palette.
    [[nodiscard]] virtual std::string mesh_vertex(std::string source) const { return source; }

    // Return the mesh stages that draw only the game's own light, with no probe, reflection, fog
    // or floating code; empty when the lighting has no such form.
    [[nodiscard]] virtual std::string game_light_vertex(std::string) const { return {}; }

    [[nodiscard]] virtual std::string game_light_fragment(std::string) const { return {}; }

    // Returns whether this frame draws nothing those stages leave out.
    [[nodiscard]] virtual bool game_light_only() const { return false; }

    // Optional prepass specialisation for static, dry groups. Unknown providers retain their
    // complete vertex shader; approving this source promises identical positions and normals.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): an override keeps the source it takes
    [[nodiscard]] virtual std::optional<std::string> rigid_depth_vertex(std::string) const {
        return std::nullopt;
    }

    // Optional dry-caster specialisation. Providers keep their complete transform by default.
    [[nodiscard]] virtual std::string dry_shadow_vertex(std::string source) const {
        return mesh_vertex(std::move(source));
    }

    // Prepares the frame's surface wetness from the joint palette texture and the live hero.
    virtual void prepare_wetness(
        const renderer::FrameInput&, unsigned, const std::optional<Instance>&
    ) {}

    // Binds the wetness prepare_wetness made to a colour shader.
    virtual void bind_wetness(const renderer::Shader&) const {}

    // Optional extra material surfaces reuse only a provider-approved geometry range.
    [[nodiscard]] virtual int surface_layers(std::uint32_t, std::uint32_t, std::uint32_t) const {
        return 0;
    }

    // Zero restores the original surface and supplies complete resources for temporal draws.
    virtual void bind_surface_layer(const renderer::Shader&, int) const {}

    // Each moby group's model, before its draws: hero-only paths can be switched off.
    virtual void bind_moby_model(const renderer::Shader&, std::uint32_t) const {}

    // Temporal coverage must use the same optional surface mask as colour rendering.
    [[nodiscard]] virtual std::string motion_fragment(std::string source) const { return source; }

    // Optional class-bound effects receive complete instances, including offscreen light-only captures.
    virtual void prepare_instances(Layer, std::span<const Instance>) {}

    // Update optional surface deformation before any depth, shadow or colour consumers.
    virtual void prepare_deformation(const renderer::FrameInput&, const LevelScene&) {}

    // Bind per-group deformation resources; false retains original mesh positions.
    virtual void bind_deformation(const renderer::Shader&, bool) const {}

    // Temporal history is retained when the optional deformation is inactive.
    [[nodiscard]] virtual bool deformation_active() const { return false; }

    // Opts into scoped transport preparation; unknown providers keep immediate sky recording.
    [[nodiscard]] virtual bool prepares_atmosphere_chain() const { return false; }

    // Optional shared camera-medium transport, prepared once after the current shadows.
    [[nodiscard]] virtual bool atmosphere_wanted(const renderer::FrameInput&) const {
        return false;
    }

    // Prepares the atmosphere for this frame's target, with the level's fog colour and parameters.
    virtual void prepare_atmosphere(
        const LevelScene&,
        const renderer::FrameInput&,
        const renderer::RenderTarget&,
        const std::array<float, 4>&,
        const std::array<float, 4>&
    ) {}

    // Draws the fog over the authored sky in the target.
    virtual void draw_atmosphere_sky(const renderer::RenderTarget&) {}

    // Returns the atmosphere GLSL the scene adds to its shaders; empty for none.
    [[nodiscard]] virtual std::string atmosphere_source() const { return {}; }

    // Binds the atmosphere's inputs to a shader built with atmosphere_source().
    virtual void bind_atmosphere(const renderer::Shader&) const {}

    // Returns whether authored (enhanced) materials replace the level's own this frame.
    [[nodiscard]] virtual bool enhanced_materials_enabled() const { return false; }

    // Returns whether a model's material slot keeps its original look under authored materials.
    [[nodiscard]] virtual bool material_original(std::uint32_t, int) const { return false; }

    // Optional shading of the authored material on the current model.
    virtual void bind_material(const renderer::Shader&, std::uint32_t, int, const Material&) const {
    }

    // Returns enhanced surface values; the original remains authoritative for classic and depth passes.
    [[nodiscard]] virtual const Material& resolve_material(
        std::uint32_t, int, const Material& original
    ) const {
        // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter): callers pass a material they hold
        return original;
    }

    // Separates cached state when different object types share the same original texture material.
    [[nodiscard]] virtual std::uint64_t material_variant(std::uint32_t, int) const { return 0; }

    // Glass assignments move ordinary geometry into the existing transparent colour pass.
    [[nodiscard]] virtual bool material_glass(std::uint32_t, int) const { return false; }

    // Returns the authored RGB multiplier for a sky shell, white for original rendering.
    [[nodiscard]] virtual std::array<float, 3> sky_tint(std::uint32_t, int) const {
        return {1, 1, 1};
    }

    // Returns the scene's mesh fragment shader `source` as the early-lit variant draws it.
    [[nodiscard]] virtual std::string early_fragment(std::string source) const = 0;

    // Returns the configured primary sunlight direction, or the authored direction without an override.
    [[nodiscard]] virtual renderer::Vec3 sunlight_direction(renderer::Vec3 authored) const = 0;

    // Returns the sunlight direction with no user override, from the level's `authored` one.
    [[nodiscard]] virtual renderer::Vec3 default_sunlight_direction(renderer::Vec3 authored) const {
        return authored;
    }

    // Primary direct-light RGB to upload in place of each set's authored colour.
    [[nodiscard]] virtual std::optional<renderer::Vec3> sunlight_colour() const {
        return std::nullopt;
    }

    // Returns the gains on the sun's and the fill light's authored colours; none leaves them as is.
    [[nodiscard]] virtual std::optional<std::array<float, 2>> directional_light_gains() const {
        return std::nullopt;
    }

    // Returns whether this GPU and build can draw the early lighting at all.
    [[nodiscard]] virtual bool early_supported() const = 0;

    // Returns whether the probe coverage view is on: colour draws then take the coverage shaders.
    [[nodiscard]] virtual bool coverage_view() const { return false; }

    // ---- The level ----

    // Finds and uploads the lighting of `level` (its probe bake), once it is on the GPU.
    virtual void load(const LevelData& level) = 0;

    // Frees its GPU objects; the context is still current.
    virtual void release() = 0;

    // ---- State ----

    // Returns whether probe data is uploaded.
    [[nodiscard]] virtual bool has_data() const = 0;

    // Why this level's bake was rejected, if loading failed.
    [[nodiscard]] virtual std::string_view load_error() const { return {}; }

    // Returns whether probe lighting is on and has data.
    [[nodiscard]] virtual bool active() const = 0;

    // Returns the probe view (probes.glsl's probe_mode): 0 original, 1 combined, 2 indirect,
    // 3 direct, 4 coverage.
    [[nodiscard]] virtual int mode() const = 0;
    // Returns the probe view `layer` is drawn with; 0 draws it with the original lighting.
    [[nodiscard]] virtual int probe_mode_for_layer(
        Layer layer, bool all_static_receivers
    ) const = 0;

    // Sets the probe view of mode().
    virtual void set_mode(int mode) = 0;
    // Sets the lighting view a placed free camera asks for on this level; empty for none.
    virtual void set_review_view(std::optional<int> view) = 0;

    // Overrides coverage for the session. An empty value follows the configured probe view.
    virtual void set_coverage_view(std::optional<bool> /*shown*/) {}

    // Turns probe lighting on or off and sets its multiplier.
    virtual void set_lighting(bool enabled, float multiplier) = 0;

    // Switches authored appearance independently of probe availability.
    virtual void set_material_overrides(bool enabled) = 0;

    // Turns the baked reflection captures on or off. Off keeps the game's own chrome.
    virtual void set_reflection_probes(bool /*enabled*/) {}

    // Sets the normal and view biases of the probe lookups, in scene units.
    virtual void set_bias(float normal, float view) = 0;

    // Runtime primary-light override; null restores the verified profile/authored direction.
    virtual void set_sunlight_direction(std::optional<renderer::Vec3> /*direction*/) {}

    // An empty override restores the authored colour and the bake profile's RGB scale.
    virtual void set_sunlight_colour(std::optional<renderer::Vec3> /*colour*/) {}

    // Shows or hides the probe placement overlay.
    virtual void set_spheres(bool shown, bool show_invalid) = 0;

    // Shows generated ceiling-source markers when the lighting provider supports them.
    virtual void set_area_lights(bool /*shown*/) {}

    // Shows capture positions and reflection influence boxes when the provider supports them.
    virtual void set_medial_axis_debug(bool /*shown*/) {}

    // Shows the environment probes when the provider supports them.
    virtual void set_environment_probe_debug(bool /*shown*/) {}

    // Returns whether the local lights are selected from the frame's depth on the GPU.
    [[nodiscard]] virtual bool needs_local_light_selection() const = 0;

    // Builds the local-light lists for the frame's depth.
    virtual void select_local_lights(
        unsigned depth, const renderer::Camera& camera, int width, int height
    ) = 0;

    // Publishes completed background lighting loads.
    virtual void update_lighting() = 0;

    // ---- Drawing ----

    // Draws placement overlays using the snapshot player position when available.
    virtual void draw_spheres(
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        std::optional<renderer::Vec3> player = std::nullopt
    ) = 0;

    // Sets the probe lighting's uniforms and textures on `shader` for `layer`.
    virtual void bind(
        const renderer::Shader& shader,
        Layer layer,
        bool all_static_receivers,
        const renderer::Camera* camera,
        bool depth_matched
    ) const = 0;

    // Draws the early lighting from the world's `depth`; `bind_lighting` sets the scene's own
    // lighting on its shader. Returns whether it drew, with `error` when it could not.
    virtual renderer::EarlyLightingCache render_early(
        unsigned depth,
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target,
        const std::function<void(const renderer::Shader&)>& bind_lighting,
        std::string& error
    ) = 0;

    // Sets the early lighting's result on `shader`.
    virtual void bind_early(
        const renderer::Shader& shader,
        const renderer::FrameInput& input,
        const renderer::RenderState& state
    ) const = 0;

    // Returns whether the early lighting drawn this frame matches `input` and `state`.
    [[nodiscard]] virtual bool early_matches(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const = 0;

    // Borrows current early cache allocations through this frame; empty keeps colour separate.
    [[nodiscard]] virtual std::span<const unsigned> early_buffers(
        const renderer::FrameInput&, const renderer::RenderState&
    ) const {
        return {};
    }
};

}  // namespace openrac::scene
