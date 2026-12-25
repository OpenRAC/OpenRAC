// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The water material (water.h): the ocean defaults, the shader sources, and the meshes the material
// draws.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/renderer/local_lights.h"
#include "polaris/enhanced/renderer/reflection_material.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/enhanced/renderer/water_internal.h"
#include "polaris/enhanced/renderer/water_window.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/target.h"

namespace openrac::enhanced::water_detail {
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): water state that water.h's free functions and the water's files share
std::atomic<bool> g_water_ready{false};
std::atomic<bool> g_ocean_ready{false};
std::mutex g_water_debug_mutex;
WaterDebugSettings g_water_debug;
// Profile and live values share the existing water controls mutex.
OceanMaterial g_ocean_profile_material;
OceanMaterial g_ocean_live_material;
std::optional<float> g_ocean_authored_roughness;
std::optional<float> g_ocean_authored_reflectivity;
std::atomic<std::uint64_t> g_water_reset_epoch{0};

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

OceanMaterial ocean_defaults() {
    auto material = g_ocean_profile_material;

    material.roughness = g_ocean_authored_roughness.value_or(material.roughness);
    material.reflectivity = g_ocean_authored_reflectivity.value_or(material.reflectivity);
    return material;
}

void begin_ocean_material(const OceanMaterial& material) {
    const std::lock_guard lock(g_water_debug_mutex);

    g_ocean_profile_material = material;
    g_ocean_live_material = ocean_defaults();
}

bool water_disabled() {
    static const bool& off = stats::probe("OPENRAC_WATER_OFF", "Original Novalis water reference");

    return off;
}

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): water_internal.h's contact water
Water* g_contact_source = nullptr;

// Compose water optics with shared lighting, reflection and scene-transmission helpers.
std::string Water::fragment_source() const {
    return recipe_sources::water_fragment_source(
        !m_ocean_pixels.empty(),
        m_ocean_spectra[0] != nullptr,
        renderer::render_opt::enabled(renderer::render_opt::Opt::WaterLocalShader)
    );
}

std::string Water::vertex_source() const {
    return recipe_sources::water_vertex_source(
        !m_ocean_pixels.empty(),
        m_ocean_spectra[0] != nullptr,
        renderer::render_opt::enabled(renderer::render_opt::Opt::WaterLocalShader)
    );
}

namespace {
// Returns true when a strip of `vertices` is off the ocean's near grid: not at its `height` or
// not on its 50-unit spacing.
bool off_ocean_grid(std::span<const renderer::EffectVertex> vertices, float height) {
    const auto& first = vertices.front();
    constexpr float kOceanTile = 50.f;  // The NTSC-U ocean pvar's near-grid spacing.

    // A strip off the ocean's 50-unit grid is not the ocean's near grid.
    return std::any_of(vertices.begin(), vertices.end(), [&](const auto& p) {
        const float x = (p.x - first.x) / kOceanTile;
        const float y = (p.y - first.y) / kOceanTile;
        return std::abs(p.z - height) > .5f || std::abs(x) > 4.01f || std::abs(y) > 4.01f
               || std::abs(x - std::round(x)) > .002f || std::abs(y - std::round(y)) > .002f;
    });
}

// Returns true when the bounds of `vertices`, grown by the wave margin, are in `view_projection`.
bool strip_in_view(
    const renderer::Mat4& view_projection, std::span<const renderer::EffectVertex> vertices
) {
    // Waves move the surface by far less than this; a strip outside the view draws nothing.
    constexpr float kWaveMargin = 4;
    renderer::Vec3 low{1e20f, 1e20f, 1e20f};
    renderer::Vec3 high{-1e20f, -1e20f, -1e20f};

    // The strip's bounds, grown by the wave margin.
    for (const auto& v : vertices) {
        const renderer::Vec3 p{v.x, v.y, v.z};

        // Grow per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], p[axis] - kWaveMargin);
            high[axis] = std::max(high[axis], p[axis] + kWaveMargin);
        }
    }

    return water_window_visible(view_projection, low, high);
}

// Copies the colour of `target`, when `copy_colour`, and its depth into the framebuffer
// `destination`.
void snapshot_scene(const renderer::RenderTarget& target, unsigned destination, bool copy_colour) {
    // Copy dimensions survive preparation until the enclosing colour scope executes the copies.
    const renderer::gpu::Rect whole{.width = target.width, .height = target.height};

    const auto copied = renderer::colour_snapshot(
        target,
        destination,
        renderer::gpu::samples_of(target.framebuffer),
        [from = target.framebuffer, destination, whole](bool depth) {
            renderer::gpu::copy(
                {.from = from,
                 .to = destination,
                 .source = whole,
                 .place = whole,
                 .pictures = depth ? renderer::gpu::kDepth : renderer::gpu::kColour}
            );
            // Logical output payload. This excludes reads, MSAA samples and packed stencil.
            stats::gauge(
                depth ? "refraction depth snapshot bytes" : "refraction colour snapshot bytes",
                double(whole.width) * whole.height * 4
            );
        },
        copy_colour ? renderer::SnapshotAttachments::ColourDepth
                    : renderer::SnapshotAttachments::Depth
    );

    // A failed copy is an error.
    if (!copied) {
        throw std::runtime_error(copied.error().message);
    }
}
}  // namespace

std::optional<renderer::EffectMesh> Water::mesh(
    const renderer::EffectStrip& strip, std::span<const renderer::EffectVertex> vertices
) {
    // Only water surfaces 1 to 7 with a whole triangle get a mesh.
    if (!m_enabled || strip.surface == 0 || strip.surface > 7 || vertices.size() < 3) {
        return std::nullopt;
    }

    // The ocean is drawn by its own mesh, once per pass.
    if (m_ocean_spectra[0] && strip.surface == 1) {
        // The ocean's mesh has been drawn this pass.
        if (m_ocean_drawn) {
            return renderer::EffectMesh{};
        }

        m_ocean_drawn = true;
        return m_mesh->prepare_ocean(
            m_ocean_eye,
            vertices.front().z,
            m_ocean_near * m_debug.ocean_near_scale,
            m_ocean_horizon * m_debug.ocean_horizon_scale
        );
    }

    // The original horizon strip and distant quad retain their GS compositing.
    if (!m_ocean_pixels.empty()) {
        const auto height = std::abs(m_coast.front()[0]) - 512.f;

        // A strip off the ocean's 50-unit grid is not the ocean's near grid.
        if (off_ocean_grid(vertices, height)) {
            return std::nullopt;
        }
    }

    // Strip culling drops strips outside the view.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::WaterStripCull)) {
        // A strip out of view draws nothing.
        if (!strip_in_view(m_view_projection, vertices)) {
            return renderer::EffectMesh{};
        }
    }

    return m_mesh->prepare(strip, vertices);
}

void Water::upload_meshes() {
    m_mesh->upload();
}

// Copy once per visible water pass; source and sampled images never alias.
renderer::EffectSceneSnapshot Water::prepare_scene(
    const renderer::FrameInput&, const renderer::RenderTarget& target, unsigned pre_particle_colour
) {
    // Water needs a target.
    if (!m_enabled || target.width <= 0 || target.height <= 0) {
        return {};
    }

    // Simulation and lighting views have no transmission. The foam mask needs scene depth only
    // for ocean shoaling, and the shoreline mask uses it for contact coverage.
    const bool foam_mask = m_debug.view == 14;

    // Debug views 1 to 11, and the foam mask without an ocean, draw no scene behind the water.
    if ((m_debug.view >= 1 && m_debug.view <= 11) || (foam_mask && !m_ocean_spectra[0])) {
        return {};
    }

    const bool needs_colour = !foam_mask && m_debug.view != 16;
    const bool copy_colour = needs_colour && pre_particle_colour == 0;

    const auto scratch = renderer::lease_surface_refraction(
        target.framebuffer, {target.width, target.height}, copy_colour
    );

    // Without scratch, the background target follows the target's size.
    if (!scratch
        && (m_background.width() != target.width || m_background.height() != target.height)) {
        std::string error;

        // A failed target turns transmission off for the frame.
        if (!m_background.create(target.width, target.height, error, 1, true)) {
            log::warn("Water scene transmission unavailable: {}", error);
            renderer::gpu::set_framebuffer(target.framebuffer);
            return {};
        }
    }

    const unsigned destination = scratch ? scratch.framebuffer : m_background.id();

    snapshot_scene(target, destination, copy_colour);
    renderer::gpu::set_framebuffer(target.framebuffer);
    const auto textures =
        scratch ? scratch.textures
                : std::array{m_background.colour_texture(), m_background.depth_texture()};
    unsigned colour = 0;

    // The copied colour, else the scene colour before particles when the water needs one.
    if (copy_colour) {
        colour = textures[0];
    } else if (needs_colour) {
        colour = pre_particle_colour;
    }

    return {colour, textures[1], target.width, target.height};
}

// Enhanced water already includes its background; legacy GS blending would add it twice.
void Water::draw_mesh(
    const renderer::Shader& shader,
    const renderer::EffectMesh& mesh,
    const renderer::gpu::DrawState& how
) {
    // An empty mesh draws nothing.
    if (mesh.draws == 0) {
        return;
    }

    renderer::gpu::DrawState unblended = how;

    unblended.blend = renderer::gpu::kReplace;
    set_draw_state(unblended);
    m_mesh->draw(shader, mesh);
}

// Bind per-surface animation and per-pass lighting, including the pre-water scene snapshot.
void Water::bind(
    const renderer::Shader& shader,
    std::uint32_t surface,
    const renderer::FrameInput& input,
    const renderer::EffectUvMotion& motion,
    const renderer::EffectSceneSnapshot& scene
) {
    shader.set("water_mesh", 0);
    shader.set("water_uv_animate", motion.enabled ? 1 : 0);
    shader.set(
        "water_uv_motion",
        motion.offset[0],
        motion.offset[1],
        motion.amplitude,
        float(motion.phase & 511u)
    );
    shader.set("water_surface", m_enabled ? int(surface) : 0);

    // The ocean is bound once per pass.
    if (!m_bound && m_ocean_texture.id() != 0) {
        bind_ocean(shader);
    }

    // The mesh and debug state are bound once per program, unless setup reuse is off.
    if (!m_bound || !renderer::render_opt::enabled(renderer::render_opt::Opt::EffectSetupReuse)) {
        bind_program(shader);
    }

    // All statically referenced Vulkan descriptors must be valid even on the original-
    // material branch. Bind once per effects pass, then only change the semantic surface.
    if (m_bound) {
        return;
    }

    m_bound = true;
    bind_scene(shader, input, scene);
    bind_material(shader);
    bind_lighting(shader, input);
}

void Water::finish_pass() {
    stats::gauge("effect water setups", m_effect_setups);
    m_mesh->finish_pass();
}

void Water::bind_ocean(const renderer::Shader& shader) const {
    // Attachment poses use this slot in the mesh pass. Probe depth uses units 30 and 31.
    constexpr int kOceanUnit = 25;

    renderer::gpu::use_texture(kOceanUnit, m_ocean_texture);
    shader.set("water_ocean_field", kOceanUnit);
    shader.set("water_ocean_grid", m_ocean_grid);
    shader.set(
        "water_ocean_modes[0]",
        std::span<const Texel>(m_ocean_modes).first(static_cast<std::size_t>(m_ocean_mode_count))
    );
    shader.set("water_ocean_amplitudes[0]", std::span<const Texel>(m_ocean_amplitudes));
    shader.set("water_ocean_mode_count", m_ocean_mode_count);
    shader.set("water_ocean_coastal", m_debug.coastal_correction ? 1 : 0);

    // The detail cascades are bound when they exist.
    if (m_ocean_detail_textures[0].id() != 0) {
        bind_ocean_detail(shader);
    }
}

void Water::set_window(const renderer::Shader& shader) const {
    shader.set("water_sim_local", 1);
    shader.set("water_sim_body", m_sim_body);
    shader.set("water_sim_height", m_sim_height);
    shader.set("water_sim_weight", m_sim_weight);
    shader.set(
        "water_sim_window",
        float(m_window_origin[0]) * .25f,
        float(m_window_origin[1]) * .25f,
        .25f,
        float(kWindowSize)
    );
}

void Water::set_surface(const renderer::Shader& shader) const {
    shader.set("water_body_count", int(m_bodies.size() / 5));
    shader.set("water_atlas[0]", std::span<const Texel>(m_atlas));
    shader.set("water_atlas_extent", float(m_atlas_width), float(m_atlas_height));
    set_window(shader);
    shader.set("water_time", float(m_time));
    shader.set("water_current_scale", m_debug.current_scale);
}

void Water::bind_program(const renderer::Shader& shader) {
    m_mesh->bind(shader);
    shader.set("water_debug_view", m_debug.view);
    shader.set("water_debug_height_limit", m_debug.displacement_limit);
    shader.set("water_fine_strength", m_debug.fine_normal_strength);
    set_window(shader);
    ++m_effect_setups;
}

void Water::bind_scene(
    const renderer::Shader& shader,
    const renderer::FrameInput& input,
    const renderer::EffectSceneSnapshot& scene
) const {
    shader.set("water_scene_ready", scene.depth ? 1 : 0);
    shader.set(
        "water_scene_extent", float(std::max(1, scene.width)), float(std::max(1, scene.height))
    );
    shader.set("water_scene_view", input.camera.view);
    const auto& projection = input.camera.projection;

    shader.set(
        "water_scene_projection", projection[10], projection[14], projection[11], projection[15]
    );
    shader.set("water_scene_colour", 26);
    shader.set("water_scene_depth", 27);
    // Valid descriptors are required even when no replacement mesh needed a snapshot.
    renderer::gpu::use_texture(26, scene.colour ? scene.colour : m_maps[1].id());
    renderer::gpu::use_texture(27, scene.depth ? scene.depth : m_maps[1].id());
}

void Water::bind_material(const renderer::Shader& shader) const {
    auto material = reflection_material_settings(ReflectionSurface::Water);

    // The ocean's own material overrides roughness and reflectivity.
    if (m_ocean_spectra[0]) {
        const auto ocean = ocean_material();

        material.roughness = ocean.roughness;
        material.reflectivity = ocean.reflectivity;
        material.strength = ocean.reflection_strength;
        shader.set("water_ocean_colour", ocean.colour[0], ocean.colour[1], ocean.colour[2]);
        shader.set(
            "water_ocean_absorption", ocean.absorption[0], ocean.absorption[1], ocean.absorption[2]
        );
    }

    shader.set("water_material", material.roughness, material.reflectivity, material.strength);
}

void Water::bind_lighting(const renderer::Shader& shader, const renderer::FrameInput& input) const {
    m_scene.bind_surface_lighting(shader, input.camera);
    shader.set("water_bodies", 11);
    shader.set("water_coast_map", 12);
    shader.set("water_wave_map", 14);
    shader.set("water_atlas[0]", std::span<const Texel>(m_atlas));
    shader.set("water_atlas_extent", float(m_atlas_width), float(m_atlas_height));
    shader.set("water_light", 2);
    shader.set("water_body_count", int(m_bodies.size() / 5));
    shader.set("water_time", float(m_time));
    shader.set("water_current_scale", m_debug.current_scale);
    shader.set(
        "water_eye", input.camera.position[0], input.camera.position[1], input.camera.position[2]
    );

    renderer::gpu::use_texels(11, m_buffers[kBodies]);
    renderer::gpu::use_texels(2, m_buffers[kLighting]);
    renderer::gpu::use_texture(12, m_maps[1]);
    renderer::gpu::use_texture(14, m_maps[0]);
}

void Water::bind_ocean_detail(const renderer::Shader& shader) const {
    // Early lighting uses these units in its compute pass.
    constexpr int kDetailUnit = 17;
    constexpr int kFineUnit = 16;

    renderer::gpu::use_texture(kDetailUnit, m_ocean_detail_textures[0]);
    shader.set("water_ocean_detail", kDetailUnit);
    renderer::gpu::use_texture(kFineUnit, m_ocean_detail_textures[1]);
    shader.set("water_ocean_fine", kFineUnit);
    constexpr int kDisplacementUnit = 20;

    renderer::gpu::use_texture(kDisplacementUnit, m_ocean_detail_textures[2]);
    shader.set("water_ocean_displacement", kDisplacementUnit);
    shader.set(
        "water_ocean_shape",
        m_ocean_choppiness,
        float(m_ocean_spectra[0]->slope_variance),
        float(m_ocean_spectra[1]->slope_variance)
    );
    shader
        .set("water_ocean_tiles", float(m_ocean_spectra[0]->tile), float(m_ocean_spectra[1]->tile));
    shader.set(
        "water_ocean_view",
        m_ocean_eye[0],
        m_ocean_eye[1],
        m_ocean_near * m_debug.ocean_near_scale,
        m_ocean_horizon * m_debug.ocean_horizon_scale
    );
    const float angle = m_debug.ocean_wind_offset * .01745329252f;

    shader.set(
        "water_ocean_tuning",
        m_debug.ocean_chop,
        m_debug.ocean_ripples,
        std::cos(angle),
        std::sin(angle)
    );
    shader.set("water_ocean_dry_count", m_ocean_dry_count);

    // Dry rectangles are sent only when there are any.
    if (m_ocean_dry_count) {
        shader.set(
            "water_ocean_dry[0]",
            std::span<const Texel>(m_ocean_dry_regions)
                .first(static_cast<std::size_t>(m_ocean_dry_count))
        );
    }
}

void Water::prepare_deformation(const renderer::FrameInput& input) {
    prepare_frame(input, false);
}

void Water::bind_deformation(const renderer::Shader& shader) const {
    renderer::gpu::use_texels(18, m_buffers[kBodies]);
    renderer::gpu::use_texture(19, m_maps[1]);
    renderer::gpu::use_texture(20, m_maps[0]);
    set_surface(shader);
}

void Water::bind_contact(const renderer::Shader& shader, std::vector<WaterBufferUse>& reads) const {
    reads.push_back(
        {m_buffers[kCoast].buffer(), m_coast.size() * sizeof(Texel), renderer::graph::Access::Read}
    );
    reads.push_back(
        {m_buffers[kBodies].buffer(),
         m_bodies.size() * sizeof(Texel),
         renderer::graph::Access::Read}
    );
    renderer::gpu::use_storage(6, m_buffers[kCoast]);
    renderer::gpu::use_storage(7, m_buffers[kBodies]);
    renderer::gpu::use_texture(12, m_maps[1]);
    renderer::gpu::use_texture(14, m_maps[0]);
    set_surface(shader);
}
}  // namespace openrac::enhanced::water_detail

namespace openrac::enhanced {
using namespace water_detail;

OceanMaterial ocean_material() {
    const std::lock_guard lock(g_water_debug_mutex);

    return g_ocean_live_material;
}

void set_ocean_material(OceanMaterial material) {
    const std::lock_guard lock(g_water_debug_mutex);

    const auto bounded = [](float value, float low, float high, float fallback) {
        return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
    };

    // Clamp each channel to its range.
    for (std::size_t i = 0; i < material.colour.size(); ++i) {
        material.colour[i] = bounded(material.colour[i], 0, 1, g_ocean_profile_material.colour[i]);
        material.absorption[i] =
            bounded(material.absorption[i], 0, 4, g_ocean_profile_material.absorption[i]);
    }

    material.roughness = bounded(material.roughness, .04f, 1, g_ocean_profile_material.roughness);
    material.reflectivity =
        bounded(material.reflectivity, 0, 1, g_ocean_profile_material.reflectivity);
    material.reflection_strength =
        bounded(material.reflection_strength, 0, 4, g_ocean_profile_material.reflection_strength);
    g_ocean_live_material = material;
}

void set_ocean_optics_defaults(std::optional<float> roughness, std::optional<float> reflectivity) {
    const std::lock_guard lock(g_water_debug_mutex);

    // A new authored roughness replaces the live one.
    if (roughness != g_ocean_authored_roughness) {
        g_ocean_authored_roughness = roughness;
        g_ocean_live_material.roughness = roughness.value_or(g_ocean_profile_material.roughness);
    }

    // A new authored reflectivity replaces the live one.
    if (reflectivity != g_ocean_authored_reflectivity) {
        g_ocean_authored_reflectivity = reflectivity;
        g_ocean_live_material.reflectivity =
            reflectivity.value_or(g_ocean_profile_material.reflectivity);
    }
}

void reset_ocean_optics(bool roughness, bool reflectivity) {
    const std::lock_guard lock(g_water_debug_mutex);
    const auto defaults = ocean_defaults();

    // Reset roughness when asked.
    if (roughness) {
        g_ocean_live_material.roughness = defaults.roughness;
    }

    // Reset reflectivity when asked.
    if (reflectivity) {
        g_ocean_live_material.reflectivity = defaults.reflectivity;
    }
}

void reset_ocean_material() {
    const std::lock_guard lock(g_water_debug_mutex);

    g_ocean_live_material = ocean_defaults();
}

WaterDebugSettings water_debug_settings() {
    const std::lock_guard lock(g_water_debug_mutex);

    return g_water_debug;
}

// Keep live simulation and optical diagnostic controls within their supported ranges.
void set_water_debug_settings(WaterDebugSettings settings) {
    const auto bounded = [](float value, float low, float high, float fallback) {
        return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
    };
    settings.current_scale = bounded(settings.current_scale, 0, 2.5f, 1);
    settings.friction = bounded(settings.friction, 0, 4, .12f);
    settings.outlet_damping = bounded(settings.outlet_damping, 0, 30, 12);
    settings.interaction_strength = bounded(settings.interaction_strength, 0, 4, 1.4f);
    settings.interaction_radius = bounded(settings.interaction_radius, .1f, 2, .54772256f);
    settings.projectile_strength = bounded(settings.projectile_strength, 0, 4, 1);
    settings.projectile_radius = bounded(settings.projectile_radius, .1f, 4, 1);
    settings.explosion_strength = bounded(settings.explosion_strength, 0, 4, 1);
    settings.explosion_radius = bounded(settings.explosion_radius, .1f, 4, 1);
    settings.displacement_limit = bounded(settings.displacement_limit, 0, .5f, .25f);
    settings.fine_normal_strength = bounded(settings.fine_normal_strength, 0, 2, 1);
    settings.ocean_chop = bounded(settings.ocean_chop, 0, 4, WaterDebugSettings{}.ocean_chop);
    settings.ocean_ripples =
        bounded(settings.ocean_ripples, 0, 4, WaterDebugSettings{}.ocean_ripples);
    settings.ocean_wind_offset = bounded(settings.ocean_wind_offset, -180, 180, 0);
    settings.ocean_near_scale = bounded(settings.ocean_near_scale, .5f, 2, 1);
    settings.ocean_horizon_scale = bounded(settings.ocean_horizon_scale, .5f, 2, 1);
    settings.view = std::clamp(settings.view, 0, 17);
    const std::lock_guard lock(g_water_debug_mutex);

    g_water_debug = settings;
}

void reset_water_simulation() {
    g_water_reset_epoch.fetch_add(1);
}

bool water_available() {
    return g_water_ready.load();
}

bool ocean_replaces_horizon() {
    return g_water_ready.load() && g_ocean_ready.load();
}

bool bind_water_contact(const renderer::Shader& shader, std::vector<WaterBufferUse>& reads) {
    // Contact needs water that is ready.
    if (!g_contact_source || !g_water_ready.load()) {
        return false;
    }

    g_contact_source->bind_contact(shader, reads);

    return true;
}

void prepare_water_deformation(const renderer::FrameInput& input) {
    // Prepare contact on the water that serves it.
    if (g_contact_source) {
        g_contact_source->prepare_deformation(input);
    }
}

bool bind_water_deformation(const renderer::Shader& shader) {
    // Deformation needs water that is ready.
    if (!g_contact_source || !g_water_ready.load()) {
        return false;
    }

    g_contact_source->bind_deformation(shader);

    return true;
}

std::unique_ptr<renderer::EffectMaterial> make_water(
    scene::LevelScene& scene, const std::filesystem::path& directory
) {
    // Water needs enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return {};
    }

    const auto ocean = directory / "ocean.wave";
    const auto path = std::filesystem::exists(ocean) ? ocean : directory / "water.bin";

    // Water needs a bake.
    if (!std::filesystem::exists(path)) {
        log::info("Enhanced water needs a local water bake beside manifest.json");
        return {};
    }

    // A bad bake is logged and the level runs without water.
    try {
        return std::make_unique<Water>(scene, path);
    } catch (const std::exception& error) {
        log::warn("Original water retained: {}", error.what());
        return {};
    }
}
}  // namespace openrac::enhanced
