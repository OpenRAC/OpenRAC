// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The enhanced lighting of a level, scene_lighting.h: each call of the scene's hook made on the
// probe lighting or the early lighting.

#include "enhanced/viewer/scene_lighting.h"

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <optional>
#include <utility>

#include "common/log.h"
#include "enhanced/renderer/reflection_material.h"
#include "enhanced/renderer/water.h"
#include "enhanced/viewer/shader_sources.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/gl/gl.h"
#include "scene/level_renderer.h"

namespace openrac::lighting {

namespace {

// The uniforms bind_surface_material sets for each material, in the order it reads their
// locations.
constexpr std::array<const char*, 3> kSurfaceUniforms = {
    "material_fallback",
    "material_dielectric",
    "material_metallic",
};

// The uniforms bind_material sets for each material, in the order it reads their locations.
constexpr std::array<const char*, 2> kObjectUniforms = {
    "object_thin_glass",
    "object_reflection_enabled",
};

const enhanced::MaterialResponse* retail_response(const scene::Material& source) {
    static const auto response =
        enhanced::material_response({}, {{"type", std::string("original")}});
    return scene::is_retail_chrome(source.metal, source.name) ? &response : nullptr;
}

// Returns the thin-glass mode of a draw: 1 for an authored glass surface, 2 for the ship's
// visor, else 0.
int thin_glass_mode(bool glass_surface, bool visor) {
    // Authored glass comes first.
    if (glass_surface) {
        return 1;
    }

    return visor ? 2 : 0;
}

// Returns the material pane's name of the chrome moby class `class_id` with the model `model`:
// Clank (87) and the wrench (71) by name, the others by their model's name.
std::string reflection_subject_name(int class_id, const std::string& model) {
    // Clank's class.
    if (class_id == 87) {
        return "Clank";
    }

    return class_id == 71 ? "Wrench" : model;
}

}  // namespace

std::string SceneLighting::mesh_vertex(std::string source) const {
    return shader_sources::mesh_vertex(std::move(source), shader_sources::runtime_options());
}

std::string SceneLighting::mesh_fragment(std::string source) const {
    return shader_sources::mesh_fragment(std::move(source), shader_sources::runtime_options());
}

namespace {

// The source options of the stages for the game's own light alone; unset where there is no such
// form: it is made for the Vulkan renderer's enhanced programs.
std::optional<shader_sources::Options> game_light_options() {
    auto options = shader_sources::runtime_options();

    // Only the Vulkan renderer's enhanced programs have the form.
    if (!options.vulkan || !options.enhanced) {
        return std::nullopt;
    }

    options.game_light = true;

    return options;
}

}  // namespace

std::string SceneLighting::game_light_vertex(std::string source) const {
    const auto options = game_light_options();

    return options ? shader_sources::mesh_vertex(std::move(source), *options) : std::string{};
}

std::string SceneLighting::game_light_fragment(std::string source) const {
    const auto options = game_light_options();

    return options ? shader_sources::mesh_fragment(std::move(source), *options) : std::string{};
}

bool SceneLighting::game_light_only() const {
    // No probe light means no reflection captures and no fog; no water means nothing floats.
    return !active() && !enhanced::water_available();
}

void SceneLighting::prepare_wetness(
    const renderer::FrameInput& input, unsigned palette, const std::optional<scene::Instance>& hero
) {
    // Snapshot session defaults once, avoiding locks in each material binding.
    m_default_fur = enhanced::fur_material_settings();
    m_default_wetness = enhanced::wetness_material_settings();
    m_wetness.prepare(input, palette, hero);
    m_fur.prepare(hero, input.camera.position);
}

void SceneLighting::bind_wetness(const renderer::Shader& shader) const {
    m_wetness.bind(shader, m_default_wetness);
    m_fur.bind(shader, m_default_fur);
}

int SceneLighting::surface_layers(
    std::uint32_t model, std::uint32_t first, std::uint32_t count
) const {
    return m_fur.shell_layers(model, first, count);
}

void SceneLighting::bind_surface_layer(const renderer::Shader& shader, int layer) const {
    // Temporal programs need the same verified palette, wetness and coverage maps as colour.
    if (layer == 0) {
        m_wetness.bind(shader);
        m_fur.bind(shader);
    }

    m_fur.bind_shell(shader, layer);
}

void SceneLighting::bind_moby_model(const renderer::Shader& shader, std::uint32_t model) const {
    m_wetness.bind_model(shader, model);
    m_fur.bind_model(shader, model, m_default_fur);
}

std::string SceneLighting::motion_fragment(std::string source) const {
    return shader_sources::motion_fragment(std::move(source), shader_sources::runtime_options());
}

void SceneLighting::prepare_deformation(
    const renderer::FrameInput& input, const scene::LevelScene& scene
) {
    m_early_lighting.prepare_cloud_noise(input);
#ifdef OPENRAC_LIGHT_AUTHORING
    // Lights attached to objects follow the joint palette, so they are updated each frame.
    if (gl::enhanced_rendering_available()) {
        const auto attached = m_object_lights.prepare(input.frame, scene.joint_palette());
        const auto applied = m_local_lights.set_attached_lights(attached);

        // A rejected set of attached lights is reported.
        if (!applied) {
            // Log each message once, not every frame.
            if (m_attachment_error != applied.error().message) {
                log::error("object lights: {}", applied.error().message);
            }

            m_attachment_error = applied.error().message;
            (void)m_local_lights.set_attached_lights({});
        } else {
            m_attachment_error.clear();
        }
    }
#endif

    // Native lights also shade material fallbacks when probe GI is unavailable.
    m_local_lights.prepare(
        input.frame,
        scene.point_lights(),
        gl::enhanced_rendering_available(),
        scene.point_emitters()
    );
    m_water_float.prepare(input, &scene);
}

void SceneLighting::bind_deformation(const renderer::Shader& shader, bool enabled) const {
    m_water_float.bind(shader, enabled);
}

bool SceneLighting::deformation_active() const {
    return enhanced::water_available();
}

bool SceneLighting::atmosphere_wanted(const renderer::FrameInput& input) const {
    return active() && m_atmosphere.wanted(input.volumetric_quality);
}

void SceneLighting::prepare_atmosphere(
    const scene::LevelScene& scene,
    const renderer::FrameInput& input,
    const renderer::RenderTarget& target,
    const std::array<float, 4>& colour,
    const std::array<float, 4>& fog
) {
    m_atmosphere.prepare(scene, input, target, colour, fog, active());
}

void SceneLighting::draw_atmosphere_sky(const renderer::RenderTarget& target) {
    m_atmosphere.draw_sky(target);
}

std::string SceneLighting::atmosphere_source() const {
    // The atmosphere is only on the Vulkan renderer with enhanced rendering.
    if (!gl::is_vulkan() || !gl::enhanced_rendering_available()) {
        return {};
    }

    return "#define OPENRAC_EFFECT_ATMOSPHERE 1\n" + enhanced::Atmosphere::sampling_source();
}

void SceneLighting::bind_atmosphere(const renderer::Shader& shader) const {
    m_atmosphere.bind(shader);
}

void SceneLighting::bind_surface_material(
    const renderer::Shader& shader, std::uint32_t model, int slot, const scene::Material& source
) const {
    // Every ordinary material resets its packed controls before the draw's immutable snapshot.
    if (gl::enhanced_rendering_available()) {
        m_foliage.bind(shader, source, m_material_overrides);
        const auto* response = retail_response(source);

        // A material without a retail response takes its authored override when overrides are on.
        if (!response && m_material_overrides) {
            response = m_materials.response(model, slot);
        }

        // Keep one pipeline mode for the common matte, non-emitting, non-leaf surfaces.
        // Cutouts can inherit the legacy foliage adapter, even without a catalog response.
        const bool special_response =
            response
            && (response->dielectric_specular || response->family_override
                || response->glass_surface || response->fallback_channels != 0);
        const bool ordinary = !source.metal && !source.cutout && !source.blend && !special_response
                              && source.emission[0] <= 0.f && source.emission[1] <= 0.f
                              && source.emission[2] <= 0.f;
        gl::glUniform1i(shader.uniform("ordinary_material"), ordinary ? 1 : 0);

        const auto at = shader.uniforms(kSurfaceUniforms);

        gl::glUniform1i(at[0], response ? response->fallback_channels : 0);
        const auto dielectric = at[1];

        gl::glUniform1f(at[2], response ? response->metallic + 1.f : 0.f);

        bind_dielectric(shader, dielectric, response);

        // Catalog families override the legacy foliage adapter only when explicitly authored.
        if (response && response->family_override) {
            gl::glUniform1f(
                shader.uniform("foliage_reflectivity"), response->reflection.reflectivity
            );
            gl::glUniform1i(
                shader.uniform("foliage_parameters0"),
                std::bit_cast<std::int32_t>(response->foliage[0])
            );
            gl::glUniform1i(
                shader.uniform("foliage_parameters1"),
                std::bit_cast<std::int32_t>(response->foliage[1])
            );
        }

        // Wetness applies to models with a material response.
        if (response) {
            bind_response_wetness(shader, model, *response);
        }
    }
}

bool SceneLighting::enhanced_materials_enabled() const {
    return m_material_overrides && gl::enhanced_rendering_available();
}

bool SceneLighting::material_original(std::uint32_t model, int slot) const {
    const auto* response =
        enhanced_materials_enabled() ? m_materials.response(model, slot) : nullptr;
    return response && response->original;
}

void SceneLighting::bind_material(
    const renderer::Shader& shader, std::uint32_t model, int slot, const scene::Material& source
) const {
    bind_surface_material(shader, model, slot, source);
    const auto* response = retail_response(source);

    // A material without a retail response takes its authored override when overrides are on.
    if (!response && m_material_overrides) {
        response = m_materials.response(model, slot);
    }

    const bool visor = source.name == enhanced::kShipVisorMaterial;
    const bool glass_surface = response && response->glass_surface;

    // The generated pane has no original-mode draw.
    const auto at = shader.uniforms(kObjectUniforms);

    gl::glUniform1i(at[0], thin_glass_mode(glass_surface, visor));
    const auto location = at[1];
    // Static glass variants omit the retail reflection gate but still need their optics.
    // Explicit optics can use the original reflective colour when no probes are available.
    constexpr int kAuthoredReflection = 2;
    const int reflection = response && response->reflection_override ? kAuthoredReflection : 1;

    const bool enabled =
        m_material_overrides && source.metal && !(response && response->original)
        && ((active() && m_probes.reflections) || reflection == kAuthoredReflection);
    gl::glUniform1i(location, enabled ? reflection : 0);

    // Only reflective packets consume these uniforms.
    if (!source.metal && !glass_surface) {
        return;
    }

    bind_reflection_material(shader, model, source, response);
}

void SceneLighting::bind_dielectric(
    const renderer::Shader& shader, int dielectric, const enhanced::MaterialResponse* response
) const {
    // Dielectric specular is set only for programs that have the uniform.
    if (dielectric < 0) {
        return;
    }

    const bool enabled = response && response->dielectric_specular;

    gl::glUniform3f(
        dielectric,
        enabled ? response->reflection.roughness : 0.f,
        enabled ? response->reflection.reflectivity : 0.f,
        enabled ? response->reflection.strength : 0.f
    );

    // Its tint and strength are only set when the response turns it on.
    if (enabled) {
        gl::glUniform3f(
            shader.uniform("material_dielectric_tint"),
            response->reflection.tint[0],
            response->reflection.tint[1],
            response->reflection.tint[2]
        );
    }
}

void SceneLighting::bind_response_wetness(
    const renderer::Shader& shader, std::uint32_t model, const enhanced::MaterialResponse& response
) const {
    m_wetness.bind_model(shader, model);

    // Original materials, and typed ones other than wet fur, stay dry.
    if (response.original || (!response.wet_fur && response.typed)) {
        gl::glUniform1i(shader.uniform("hero_wetness_enabled"), 0);
    }

    // Inherited values reset the preceding material's overrides within the same shader run.
    if (m_fur.hero_model(model)) {
        m_fur.bind_material(shader, response.fur_override ? response.fur : m_default_fur);
    }

    m_wetness
        .bind_material(shader, response.wetness_override ? response.wetness : m_default_wetness);
}

void SceneLighting::bind_reflection_material(
    const renderer::Shader& shader,
    std::uint32_t model,
    const scene::Material& source,
    const enhanced::MaterialResponse* response
) const {
    const bool glass_surface = response && response->glass_surface;
    const auto found = m_reflection_classes.find(model);
    const int class_id = found != m_reflection_classes.end() ? found->second : -1;

    const auto material =
        response ? response->reflection : enhanced::reflection_material_for(source.name, class_id);

    // Glass takes its tint and transmission from the response.
    if (glass_surface) {
        const auto& glass = response->glass;

        gl::glUniform4f(
            shader.uniform("object_glass_transmission"),
            glass.tint[0],
            glass.tint[1],
            glass.tint[2],
            glass.transmission
        );
        gl::glUniform2f(
            shader.uniform("object_glass_texture"),
            glass.texture_colour,
            glass.texture_alpha ? 1.f : 0.f
        );
    }

    gl::glUniform3f(
        shader.uniform("object_reflection_material"),
        material.roughness,
        material.reflectivity,
        material.strength
    );
    gl::glUniform4f(
        shader.uniform("object_reflection_tint"),
        material.tint[0],
        material.tint[1],
        material.tint[2],
        material.opacity
    );
}

const scene::Material& SceneLighting::resolve_material(
    std::uint32_t model, int slot, const scene::Material& original
) const {
    // Retail chrome keeps its original material.
    if (scene::is_retail_chrome(original.metal, original.name)) {
        // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter): callers pass a level material
        return original;
    }

    const auto* binding = m_material_overrides && gl::enhanced_rendering_available()
                              ? m_materials.find(model, slot)
                              : nullptr;

    // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter): callers pass a level material
    return binding ? binding->surface() : original;
}

std::uint64_t SceneLighting::material_variant(std::uint32_t model, int slot) const {
    const auto* binding = m_material_overrides && gl::enhanced_rendering_available()
                              ? m_materials.find(model, slot)
                              : nullptr;
    return binding ? binding->variant() : 0;
}

bool SceneLighting::material_glass(std::uint32_t model, int slot) const {
    const auto* response =
        enhanced_materials_enabled() ? m_materials.response(model, slot) : nullptr;

    // Only a response marked as a glass surface is glass. Restored retail chrome always uses its
    // original reflective packet, even if its hidden catalog entry was edited. The visible
    // colour/replacement slot owns the material choice.
    return response && response->glass_surface && !response->retail_chrome;
}

std::array<float, 3> SceneLighting::sky_tint(std::uint32_t model, int slot) const {
    // Classic rendering keeps the exported sky colours.
    const auto* response = m_material_overrides && gl::enhanced_rendering_available()
                               ? m_materials.response(model, slot)
                               : nullptr;

    return response ? response->sky_tint : std::array<float, 3>{1, 1, 1};
}

std::string SceneLighting::early_fragment(std::string source) const {
    return shader_sources::early_fragment(std::move(source), shader_sources::runtime_options());
}

// Keeps the level renderer's direct-light and shadow direction aligned.
renderer::Vec3 SceneLighting::sunlight_direction(renderer::Vec3 authored) const {
    return m_probes.sunlight_direction(authored);
}

renderer::Vec3 SceneLighting::default_sunlight_direction(renderer::Vec3 authored) const {
    return m_probes.default_sunlight_direction(authored);
}

std::optional<renderer::Vec3> SceneLighting::sunlight_colour() const {
    return m_probes.runtime_sunlight_colour;
}

std::optional<std::array<float, 2>> SceneLighting::directional_light_gains() const {
    return m_probes.directional_light_gains();
}

bool SceneLighting::early_supported() const {
    return EarlyLighting::supported();
}

std::vector<enhanced::ReflectionSubject> SceneLighting::reflection_subjects(
    const scene::LevelData& level
) {
    m_reflection_classes.clear();
    std::vector<enhanced::ReflectionSubject> subjects;

    // List the reflection subjects of each moby class that has its own model.
    for (const auto& [class_id, entry] : level.moby_classes) {
        const auto [model, stand_in] = entry;

        // Stand-in models are shared, so they are not subjects.
        if (stand_in) {
            continue;
        }

        m_reflection_classes[model] = class_id;

        // A class whose model the level does not have has nothing to reflect.
        if (model >= level.models.size()) {
            continue;
        }

        const auto& source = level.models[model];

        const bool chrome =
            std::any_of(source.primitives.begin(), source.primitives.end(), [&](const auto& p) {
                return level.materials[static_cast<std::size_t>(p.material)].metal;
            });

        // Chrome classes are named for the material pane; Clank (87) and the wrench (71) by name.
        if (chrome) {
            subjects.push_back({class_id, reflection_subject_name(class_id, source.name), {}});
        }
    }

    return subjects;
}

void SceneLighting::load_materials(const scene::LevelData& level) {
    // Foliage is optional: bad material authoring must not disable unrelated enhanced lighting.
    if (gl::enhanced_rendering_available()) {
        const auto foliage = m_foliage.load(level);

        // A level without foliage materials still runs.
        if (!foliage) {
            log::warn("foliage materials: {}", foliage.error().message);
        }

        log::info("foliage materials: {} reviewed textures matched", m_foliage.size());
    }

    // Material resolution is CPU-only and completes before any colour draw can use the cache.
    const auto materials = m_materials.load(level);

    // A level without material overrides still runs.
    if (!materials) {
        log::warn("material overrides: {}", log::tidy(materials.error().message));
    }

    const auto editor = m_materials.editor();

    // Report what the override file binds.
    if (editor && editor->bindings) {
        log::info(
            "material overrides: {} bindings, {} foliage",
            editor->bindings->bindings.size(),
            editor->foliage_bindings
        );
    }
}

void SceneLighting::load(const scene::LevelData& level) {
#ifdef OPENRAC_LIGHT_AUTHORING
    // Object lights are loaded for light authoring only.
    if (gl::enhanced_rendering_available()) {
        m_object_lights.load(level);
    }
#endif

    enhanced::set_reflection_subjects(reflection_subjects(level));
    m_probes.load(level);

    load_materials(level);
    m_wetness.load(level);
    m_fur.load(level, enhanced::fur_profile(level.game));
    m_water_float.load();
    m_atmosphere.load(level.sky_panorama, level.atmosphere);
}

void SceneLighting::release() {
#ifdef OPENRAC_LIGHT_AUTHORING
    m_attachment_error.clear();
    m_object_lights.release();
#endif
    m_local_lights.release();
    m_wetness.release();
    m_fur.release();
    m_foliage.clear();
    m_materials.clear();
    m_water_float.release();
    m_atmosphere.release();
    m_probes.release();
    m_early_lighting.release();
}

std::string_view SceneLighting::load_error() const {
    return m_probes.load_error();
}

bool SceneLighting::has_data() const {
    return m_probes.has_data();
}

bool SceneLighting::active() const {
    return m_probes.active();
}

int SceneLighting::mode() const {
    return m_probes.view_mode();
}

void SceneLighting::set_mode(int mode) {
    m_probes.mode = mode;
}

void SceneLighting::set_review_view(std::optional<int> view) {
    m_probes.review_view = view;
}

void SceneLighting::set_coverage_view(std::optional<bool> shown) {
    m_probes.coverage_override = shown;
}

void SceneLighting::set_lighting(bool enabled, float multiplier) {
    m_probes.enabled = enabled;
    m_probes.gi_multiplier = multiplier;
}

void SceneLighting::set_sunlight_direction(std::optional<renderer::Vec3> direction) {
    m_probes.runtime_sunlight_direction = direction;
}

void SceneLighting::set_sunlight_colour(std::optional<renderer::Vec3> colour) {
    m_probes.runtime_sunlight_colour = colour;
}

// A missing bake changes lighting, while this switch follows the submitted graphics settings.
void SceneLighting::set_material_overrides(bool enabled) {
    m_material_overrides = enabled;
}

void SceneLighting::set_reflection_probes(bool enabled) {
    m_probes.reflections = enabled;
}

void SceneLighting::set_bias(float normal, float view) {
    m_probes.normal_bias = normal;
    m_probes.view_bias = view;
}

void SceneLighting::set_spheres(bool shown, bool show_invalid) {
    m_probes.show_spheres = shown || m_probes.environment_spheres;
    m_probes.show_invalid_slots = show_invalid;
}

void SceneLighting::set_area_lights(bool shown) {
    m_probes.show_area_lights = shown;
}

bool SceneLighting::needs_local_light_selection() const {
    return active() && gl::is_vulkan();
}

void SceneLighting::set_medial_axis_debug(bool shown) {
    m_probes.show_medial_axis = shown;
}

void SceneLighting::set_environment_probe_debug(bool shown) {
    m_probes.show_environment_probes = shown;
}

void SceneLighting::select_local_lights(
    unsigned depth, const renderer::Camera& camera, int width, int height
) {
    m_local_lights.dispatch(depth, camera, width, height);
}

void SceneLighting::update_lighting() {
    m_probes.update();
}

void SceneLighting::draw_spheres(
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    std::optional<renderer::Vec3> player
) {
    m_probes.draw_spheres(input, state, player);
}

void SceneLighting::bind(
    const renderer::Shader& shader,
    scene::Layer layer,
    bool all_static_receivers,
    const renderer::Camera* camera,
    bool depth_matched
) const {
    m_probes.bind(shader, layer, all_static_receivers, camera);
    m_local_lights.bind(shader, camera, depth_matched);
    m_atmosphere.bind(shader);
}

renderer::EarlyLightingCache SceneLighting::render_early(
    unsigned depth,
    const renderer::FrameInput& input,
    const renderer::RenderTarget& target,
    const std::function<void(const renderer::Shader&)>& bind_lighting,
    std::string& error
) {
    return m_early_lighting.render(depth, input, target, bind_lighting, error)
               ? m_early_lighting.cache()
               : renderer::EarlyLightingCache{};
}

void SceneLighting::bind_early(
    const renderer::Shader& shader,
    const renderer::FrameInput& input,
    const renderer::RenderState& state
) const {
    m_early_lighting.bind(shader, input, state);
}

bool SceneLighting::early_matches(
    const renderer::FrameInput& input, const renderer::RenderState& state
) const {
    // The coverage view draws with its own shaders (coverage_view).
    return !coverage_view() && m_early_lighting.matches(input, state);
}

std::span<const unsigned> SceneLighting::early_buffers(
    const renderer::FrameInput& input, const renderer::RenderState& state
) const {
    return m_early_lighting.buffers(input, state);
}

bool SceneLighting::set_probe_volume(
    const ProbeVolume& volume, std::string& error, const ProbeVolume* dense
) {
    return m_probes.upload(volume, error, dense);
}

bool SceneLighting::set_probe_regions(
    const ProbeVolume& volume, std::vector<ProbeVolume> regions, std::string& error
) {
    return m_probes.upload_regions(volume, std::move(regions), error);
}

SceneLighting& use_scene_lighting(scene::LevelScene& scene) {
    auto lighting = std::make_unique<SceneLighting>();
    SceneLighting& registered = *lighting;

    scene.set_level_lighting(std::move(lighting));
    return registered;
}

SceneLighting* scene_lighting(scene::LevelScene& scene) {
    return dynamic_cast<SceneLighting*>(scene.level_lighting());
}

}  // namespace openrac::lighting
