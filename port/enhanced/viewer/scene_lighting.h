// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The enhanced renderer's lighting of a level, registered with the scene's lighting hook
// (scene/level_lighting.h): the probe lighting (probe_lighting.h) and the early lighting
// (early_lighting.h) of one LevelScene, behind the calls the level renderer makes. Whoever makes a
// LevelScene registers one with use_scene_lighting (the game programs, the viewer, the tests); the
// probe bake an in-memory provider hands over goes through scene_lighting.

#pragma once

#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#ifdef OPENRAC_LIGHT_AUTHORING
#include "enhanced/lighting/object_lights.h"
#endif
#include "enhanced/lighting/probes.h"
#include "enhanced/renderer/atmosphere.h"
#include "enhanced/renderer/foliage.h"
#include "enhanced/renderer/fur.h"
#include "enhanced/renderer/local_lights.h"
#include "enhanced/renderer/material_runtime.h"
#include "enhanced/renderer/water_float.h"
#include "enhanced/renderer/wetness.h"
#include "enhanced/viewer/early_lighting.h"
#include "enhanced/viewer/probe_lighting.h"
#include "scene/level_lighting.h"

namespace openrac::scene {
class LevelScene;
}  // namespace openrac::scene

namespace openrac::lighting {

// The probe and early lighting of one LevelScene. The scene owns it once registered.
class SceneLighting final : public scene::LevelLighting {
public:
    // Access requires exclusive scene ownership after the render worker has completed.
    enhanced::MaterialRuntime& materials() { return m_materials; }

    // UI editing is permitted only after the frontend has joined the render worker.
    enhanced::FoliageMaterials& foliage_materials() { return m_foliage; }

    // Thread-safe authoring input; replaces the level's unshadowed point/spot lights atomically.
    Result<void> set_local_lights(std::span<const enhanced::LocalLight> lights) {
        return m_local_lights.set_lights(lights);
    }

    // Session-only all-lights reference for validation and profiling.
    void set_local_light_reference(bool reference) { m_local_lights.reference = reference; }

    std::string mesh_fragment(std::string source) const override;
    std::string mesh_vertex(std::string source) const override;
    std::string game_light_vertex(std::string source) const override;
    std::string game_light_fragment(std::string source) const override;
    bool game_light_only() const override;

    std::optional<std::string> rigid_depth_vertex(std::string source) const override {
        return source;
    }

    // Water attachments are the only position deformation supplied by this provider.
    std::string dry_shadow_vertex(std::string source) const override { return source; }

    void prepare_wetness(
        const renderer::FrameInput& input,
        unsigned palette,
        const std::optional<scene::Instance>& hero
    ) override;
    void bind_wetness(const renderer::Shader& shader) const override;
    int surface_layers(
        std::uint32_t model, std::uint32_t first, std::uint32_t count
    ) const override;
    void bind_surface_layer(const renderer::Shader& shader, int layer) const override;
    void bind_moby_model(const renderer::Shader& shader, std::uint32_t model) const override;
    std::string motion_fragment(std::string source) const override;

#ifdef OPENRAC_LIGHT_AUTHORING
    void prepare_instances(
        scene::Layer layer, std::span<const scene::Instance> instances
    ) override {
        m_object_lights.instances(layer, instances);
    }
#endif

    void prepare_deformation(
        const renderer::FrameInput& input, const scene::LevelScene& scene
    ) override;
    void bind_deformation(const renderer::Shader& shader, bool enabled) const override;
    bool deformation_active() const override;

    bool prepares_atmosphere_chain() const override { return true; }

    bool atmosphere_wanted(const renderer::FrameInput&) const override;
    void prepare_atmosphere(
        const scene::LevelScene&,
        const renderer::FrameInput&,
        const renderer::RenderTarget&,
        const std::array<float, 4>&,
        const std::array<float, 4>&
    ) override;
    void draw_atmosphere_sky(const renderer::RenderTarget&) override;
    std::string atmosphere_source() const override;
    void bind_atmosphere(const renderer::Shader&) const override;
    bool enhanced_materials_enabled() const override;
    bool material_original(std::uint32_t model, int slot) const override;
    void bind_material(
        const renderer::Shader& shader,
        std::uint32_t model,
        int slot,
        const scene::Material& material
    ) const override;
    const scene::Material& resolve_material(
        std::uint32_t model, int slot, const scene::Material& original
    ) const override;
    std::uint64_t material_variant(std::uint32_t model, int slot) const override;
    bool material_glass(std::uint32_t model, int slot) const override;
    std::array<float, 3> sky_tint(std::uint32_t model, int slot) const override;
    std::string early_fragment(std::string source) const override;

    bool coverage_view() const override { return mode() == 4; }

    int probe_mode_for_layer(scene::Layer layer, bool all_static_receivers) const override {
        return m_probes.mode_for_layer(layer, all_static_receivers);
    }

    // Resolves the primary sunlight override for direct lighting and shadows.
    renderer::Vec3 sunlight_direction(renderer::Vec3 authored) const override;
    renderer::Vec3 default_sunlight_direction(renderer::Vec3 authored) const override;
    std::optional<renderer::Vec3> sunlight_colour() const override;
    std::optional<std::array<float, 2>> directional_light_gains() const override;

    bool early_supported() const override;

    void load(const scene::LevelData& level) override;
    void release() override;

    bool has_data() const override;
    std::string_view load_error() const override;
    bool active() const override;
    int mode() const override;
    void set_mode(int mode) override;
    void set_review_view(std::optional<int> view) override;
    void set_coverage_view(std::optional<bool> shown) override;
    void set_lighting(bool enabled, float multiplier) override;
    void set_material_overrides(bool enabled) override;
    void set_reflection_probes(bool enabled) override;
    void set_bias(float normal, float view) override;
    void set_sunlight_direction(std::optional<renderer::Vec3> direction) override;
    void set_sunlight_colour(std::optional<renderer::Vec3> colour) override;
    void set_spheres(bool shown, bool show_invalid) override;
    void set_area_lights(bool shown) override;
    void set_medial_axis_debug(bool shown) override;
    void set_environment_probe_debug(bool shown) override;
    bool needs_local_light_selection() const override;
    void select_local_lights(
        unsigned depth, const renderer::Camera& camera, int width, int height
    ) override;
    void update_lighting() override;

    void draw_spheres(
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        std::optional<renderer::Vec3> player = std::nullopt
    ) override;
    void bind(
        const renderer::Shader& shader,
        scene::Layer layer,
        bool all_static_receivers,
        const renderer::Camera* camera,
        bool depth_matched
    ) const override;
    renderer::EarlyLightingCache render_early(
        unsigned depth,
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target,
        const std::function<void(const renderer::Shader&)>& bind_lighting,
        std::string& error
    ) override;
    void bind_early(
        const renderer::Shader& shader,
        const renderer::FrameInput& input,
        const renderer::RenderState& state
    ) const override;
    bool early_matches(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const override;
    std::span<const unsigned> early_buffers(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const override;

    // Uploads a probe volume an in-memory provider made (and its dense volume); the provider has
    // checked the scene's and the bake's identity. False with `error` when it cannot be uploaded.
    bool set_probe_volume(
        const ProbeVolume& volume, std::string& error, const ProbeVolume* dense = nullptr
    );

    // Uploads streamed probe regions over `volume`. False with `error` when they cannot be.
    bool set_probe_regions(
        const ProbeVolume& volume, std::vector<ProbeVolume> regions, std::string& error
    );

private:
    // Binds cached leaf/fur/wetness response independently of reflective packet uniforms.
    void bind_surface_material(
        const renderer::Shader& shader, std::uint32_t model, int slot, const scene::Material& source
    ) const;
    // Sets the dielectric specular of `response` at the uniform `dielectric`, or turns it off.
    void bind_dielectric(
        const renderer::Shader& shader, int dielectric, const enhanced::MaterialResponse* response
    ) const;
    // Binds the wetness and fur of `response`, a slot's of `model`.
    void bind_response_wetness(
        const renderer::Shader& shader,
        std::uint32_t model,
        const enhanced::MaterialResponse& response
    ) const;
    // Sets the reflection, and the glass of a glass surface, of `source` on `model`.
    void bind_reflection_material(
        const renderer::Shader& shader,
        std::uint32_t model,
        const scene::Material& source,
        const enhanced::MaterialResponse* response
    ) const;
    // Lists the chrome moby classes of `level` for the material pane and remembers each model's
    // class.
    std::vector<enhanced::ReflectionSubject> reflection_subjects(const scene::LevelData& level);
    // Loads the foliage and material overrides of `level`; a level without them still runs.
    void load_materials(const scene::LevelData& level);
    std::map<std::uint32_t, int>
        m_reflection_classes;  // Authored object identity for chrome overrides.
#ifdef OPENRAC_LIGHT_AUTHORING
    std::string m_attachment_error;          // Deduplicates malformed-profile/capacity diagnostics.
    enhanced::ObjectLights m_object_lights;  // Authored lights carried by objects.
#endif
    enhanced::LocalLights m_local_lights;  // Render-thread table and complete tile masks.
    enhanced::FurMaterialSettings
        m_default_fur;  // Render-thread session defaults, snapped once per frame.
    enhanced::WetnessMaterialSettings
        m_default_wetness;                  // Render-thread defaults for unoverridden slots.
    enhanced::HeroWetness m_wetness;        // Hero wetness state.
    bool m_material_overrides = true;       // The viewer enables appearance by default.
    enhanced::MaterialRuntime m_materials;  // Unified typed bindings and sparse authoring state.
    enhanced::FoliageMaterials m_foliage;   // Reviewed per-material thin-sheet response.
    enhanced::HeroFur m_fur;                // Hero fur state.
    enhanced::WaterFloat m_water_float;     // Floating objects on the water.
    enhanced::Atmosphere m_atmosphere;      // Fog and sky scattering.
    ProbeLighting m_probes;                 // The level's probe bake on the GPU.
    EarlyLighting m_early_lighting;         // The early-lit world's per-pixel lighting.
};

// Registers a SceneLighting with `scene`, replacing what it had, and returns it.
SceneLighting& use_scene_lighting(scene::LevelScene& scene);

// Returns the SceneLighting registered with `scene`, or null when it has another or none.
SceneLighting* scene_lighting(scene::LevelScene& scene);

}  // namespace openrac::lighting
