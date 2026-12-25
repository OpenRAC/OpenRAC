// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LevelScene's lighting, part of level_renderer.h: the early lighting pass and the uniforms the
// lit shaders read (light sets, point lights, sun, hero and cloud shadows, the atmosphere).

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <stdexcept>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/hero_shadow.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/moby_passes.h"
#include "polaris/features/scene/shadow_atlas.h"
#include "polaris/gpu/slots.h"
#include "renderer_shaders.h"
#include "scene_shaders.h"

namespace openrac::scene {
using namespace render_detail;

namespace {

// The sun cascades' map samplers and matrices, by cascade.
constexpr std::array<const char*, 4> kSunShadowMapNames =
    {"sun_shadow_map0", "sun_shadow_map1", "sun_shadow_map2", "sun_shadow_map3"};
constexpr std::array<const char*, 4> kSunShadowMatrixNames = {
    "sun_shadow_matrix[0]", "sun_shadow_matrix[1]", "sun_shadow_matrix[2]", "sun_shadow_matrix[3]"
};

// Returns the atlas's five rectangles of `layout` as five vec4s, one row each, in the order the
// shader reads them.
std::array<float, 20> packed_atlas_rects(const ShadowAtlasLayout& layout) {
    std::array<float, 20> result{};

    // Pack the rectangles as five vec4s, one row each.
    for (unsigned i = 0; i < 5; ++i) {
        // A rectangle's four integers, in the order the shader reads them.
        for (unsigned j = 0; j < 4; ++j) {
            result[4 * i + j] = static_cast<float>(layout.rects[i][j]);
        }
    }

    return result;
}

}  // namespace

bool LevelScene::needs_early_lighting(const renderer::FrameInput& /*input*/) const {
    // The indirect and coverage views inspect actual probes, including gaps filled by the cache.
    // Without probe lighting the shadows are looked up per pixel instead: the early pass would
    // need the depth prepass, which costs more than the lookups.
    return probe_data_available() && m_early_capable && m_lighting->early_supported()
           && m_lighting->mode() != 2 && m_lighting->mode() != 4 && m_lighting->active();
}

std::span<const unsigned> LevelScene::opaque_colour_buffers(
    const renderer::FrameInput& input, const renderer::RenderState& state
) const {
    // Scenes without a registered cache retain the standalone colour path.
    if (!m_lighting) {
        return {};
    }

    return m_lighting->early_buffers(input, state);
}

void LevelScene::bind_shadow_atlas(const renderer::Shader& shader) const {
    shader.set("shadow_atlas_enabled", m_shadow_atlas_active ? 1 : 0);

    // The atlas's five rectangles go up only when the shadows share one atlas.
    if (m_shadow_atlas_active) {
        const auto packed = packed_atlas_rects(m_shadow_layout);

        shader.set("shadow_atlas_rects", packed);
    }
}

void LevelScene::bind_hero_shadow(const renderer::Shader& shader) const {
    // Hero shadows exist only with enhanced rendering; the classic shaders have no such uniforms.
    if (!renderer::enhanced_rendering_available()) {
        return;
    }

    shader.set("hero_shadow_enabled", m_hero_ready ? 1 : 0);
    bind_shadow_atlas(shader);
    shader.set("hero_shadow_airborne", m_hero_airborne ? 1 : 0);
    shader.set("hero_shadow_air_blend", m_hero_transition.value);
    const auto& [x, y, z] = m_hero_shadow_up;
    shader.set("hero_shadow_up_offset", x, y, z - 1.f);
    shader.set("hero_shadow_map", 6);
    shader.set("hero_shadow_matrix", m_hero_matrix);

    // The hero's map is bound only once it has been drawn: the atlas, or its own map.
    if (m_hero_ready) {
        renderer::gpu::use_texture(
            6, m_shadow_atlas_active ? m_shadow_atlas->depth_texture() : m_hero_map->depth_texture()
        );
    }
}

std::string LevelScene::atmosphere_source() const {
    return m_lighting ? m_lighting->atmosphere_source() : std::string{};
}

void LevelScene::bind_atmosphere(const renderer::Shader& shader) const {
    // Without a lighting hook the atmosphere has nothing to bind.
    if (m_lighting) {
        m_lighting->bind_atmosphere(shader);
    }
}

std::optional<renderer::Vec3> LevelScene::authored_light_direction(bool fill) const {
    renderer::Vec3 direction;

    std::copy_n(
        m_level_directional_lights.data() + (fill ? 12 : 4), direction.size(), direction.begin()
    );
    const float squared = renderer::dot(direction, direction);

    return std::isfinite(squared) && squared > 1e-8f ? std::optional{direction} : std::nullopt;
}

renderer::Vec3 LevelScene::authored_light_colour(bool fill) const {
    const auto offset = fill ? 8 : 0;
    const auto gains = m_lighting ? m_lighting->directional_light_gains() : std::nullopt;
    const float gain = gains ? (*gains)[fill ? 1 : 0] : 1.f;

    return {
        m_level_directional_lights[offset] * gain,
        m_level_directional_lights[offset + 1] * gain,
        m_level_directional_lights[offset + 2] * gain
    };
}

void LevelScene::bind_light_sets(const renderer::Shader& shader) const {
    const auto classic = shader.uniform("light_sets");

    // The classic light sets go up only to shaders that read them, and only when all 16 are set.
    if (classic >= 0 && m_light_sets.size() == std::size_t{16} * 16) {
        shader.set(classic, m_light_sets);
    }

    const auto enhanced = shader.uniform("level_directional_lights");

    // A shader without Enhanced direct lights has nothing more to bind.
    if (enhanced < 0) {
        return;
    }

    const auto colour = m_lighting ? m_lighting->sunlight_colour() : std::nullopt;
    const auto gains = m_lighting ? m_lighting->directional_light_gains() : std::nullopt;
    const auto scales = gains.value_or(std::array{1.f, 1.f});
    auto lights = m_level_directional_lights;

    // A fill direction set from outside replaces the level's own (floats 12 to 14).
    if (m_fill_direction_override) {
        std::ranges::copy(*m_fill_direction_override, lights.begin() + 12);
    }

    // Explicit RGB replaces the profiled colour. Intensity applies to either colour source.
    for (std::size_t channel = 0; channel < 3; ++channel) {
        lights[channel] = m_directional_intensity[0]
                          * (colour ? (*colour)[channel] : lights[channel] * scales[0]);
        const auto fill = channel + 8;

        const float fill_colour =
            m_fill_colour_override ? (*m_fill_colour_override)[channel] : lights[fill] * scales[1];
        lights[fill] = m_fill_light_enabled ? fill_colour * m_directional_intensity[1] : 0.f;
    }

    // The enhanced directional bank is constant for this view; normalize each direction once.
    for (const auto offset : {4u, 12u}) {
        const renderer::Vec3 direction{lights[offset], lights[offset + 1], lights[offset + 2]};

        const auto unit = renderer::dot(direction, direction) > 1e-12f
                              ? renderer::normalize(direction)
                              : renderer::Vec3{};
        std::ranges::copy(unit, lights.begin() + offset);
    }

    shader.set(enhanced, lights);
}

void LevelScene::bind_surface_lighting(
    const renderer::Shader& shader, const renderer::Camera& camera
) const {
    bind_light_sets(shader);
    std::array<float, 32> positions{};
    std::array<float, 32> colours{};

    // Split the eight point lights (colour, then position and radius) into two arrays.
    for (std::size_t i = 0; i < 8; ++i) {
        std::copy_n(m_point_lights.data() + i * 8, 4, colours.data() + i * 4);
        std::copy_n(m_point_lights.data() + i * 8 + 4, 4, positions.data() + i * 4);
    }

    shader.set("probe_point_position", positions);
    shader.set("probe_point_colour", colours);

    // The lighting hook binds its terrain lighting for this camera.
    if (m_lighting) {
        m_lighting->bind(shader, Layer::Terrain, true, &camera, false);
    }

    bind_sun_shadow(shader, camera);
}

void LevelScene::bind_sun_shadow(
    const renderer::Shader& shader, const renderer::Camera& camera, renderer::ShadowFilter filter
) const {
    // Sun shadows exist only with enhanced rendering; the classic shaders have no such uniforms.
    if (!renderer::enhanced_rendering_available()) {
        return;
    }

    shader.set("sun_shadow_enabled", m_sun_ready ? 1 : 0);
    shader.set("sun_shadow_count", m_shadow_cascades.main);
    shader.set("fill_shadow_count", m_sun_ready ? static_cast<int>(m_fill_shadow_count) : 0);
    shader.set("fill_shadow_ends", m_fill_shadow_ends);
    shader.set("fill_shadow_near", m_fill_shadow_near);
    shader.set("ship_fill_shadow_enabled", m_sun_ready && m_ship_fill_ready);
    const auto fill_travel = renderer::dot(m_fill_direction, m_fill_direction) > 1e-12f
                                 ? renderer::normalize(m_fill_direction)
                                 : renderer::Vec3{};
    shader.set("fill_shadow_direction", fill_travel[0], fill_travel[1], fill_travel[2]);
    shader.set("sun_shadow_fast", filter == renderer::ShadowFilter::Fast ? 1 : 0);
    shader.set("sun_shadow_separate_maps", separate_sun_maps());
    bind_shadow_atlas(shader);
    shader.set("sun_shadow_ends", m_sun_cascades.ends);
    shader.set("sun_shadow_near", m_sun_cascades.near_distance);
    // Cascade selection follows the gameplay view during inspection, independently of the observer.
    const auto& shadow_camera = m_sun_ready ? m_sun_camera : camera;

    shader.set("sun_shadow_view", shadow_camera.view);

    // Each cascade reads its map from texture unit 7 on.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        shader.set(kSunShadowMapNames[i], static_cast<int>(7 + i));
        shader.set(kSunShadowMatrixNames[i], m_sun_cascades.matrices[i]);

        // Textures are bound only once the sun's maps are drawn this frame.
        if (m_sun_ready) {
            renderer::gpu::use_texture(7 + i, sun_cascade_texture(i));
        }
    }
}

int LevelScene::separate_sun_maps() const {
    int separate = 0;

    // A bit per cascade that reads its own scrolling map instead of the shared one.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // This cascade scrolls with the camera, so it has its own combined map.
        if (m_scroll_shadows[i].active) {
            separate |= 1 << i;
        }
    }

    return separate;
}

unsigned LevelScene::sun_cascade_texture(unsigned cascade) const {
    // A cascade that scrolls reads its own combined map.
    if (m_scroll_shadows[cascade].active) {
        return m_scroll_shadows[cascade].combined.id();
    }

    // One that does not reads the atlas, or its own map without one.
    if (m_shadow_atlas_active) {
        return m_shadow_atlas->depth_texture();
    }

    return m_sun_maps[cascade] ? m_sun_maps[cascade]->depth_texture() : 0;
}

void LevelScene::render_early_lighting(
    const renderer::SurfaceLightingInputs& surface,
    const renderer::FrameInput& input,
    renderer::RenderState& state
) {
    // Atmosphere may already have drawn the current maps before the sky. No scene or
    // camera update occurs between that preparation and this frame's early lighting.
    if (!state.world_shadows_prepared
        || !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFrameReuse)) {
        prepare_shadows(input, state);
    }

    state.world_shadows_prepared = true;
    std::string error;

    const auto bind_lighting = [&](const renderer::Shader& shader) {
        m_lighting->bind(shader, Layer::Terrain, true, &input.camera, true);
        bind_sun_shadow(shader, input.camera, input.shadow_filter);
        bind_cloud_shadows(shader, input, true);
        bind_hero_shadow(shader);
        shader.set("early_ao_enabled", surface.raw_ambient_visibility != 0 ? 1 : 0);
        shader.set("early_ao", 18);
        shader.set("early_ao_scale", surface.ao_scale);
        shader.set("early_ao_strength", std::clamp(surface.ao_strength, 0.0f, 3.0f));
        renderer::gpu::use_texels(18, surface.raw_ambient_visibility);
    };
    // Drawn only where it is needed (needs_early_lighting), which takes registered lighting.
    auto target = state.target;

    target.normal_texture = surface.normals;
    state.early_lighting = m_lighting
                               ? m_lighting->render_early(
                                     surface.depth, input, target, std::cref(bind_lighting), error
                                 )
                               : renderer::EarlyLightingCache{};
    stats::gauge("early lighting active", state.early_lighting ? 1 : 0);

    // A failed early lighting pass is logged; the frame goes on without it.
    if (!error.empty()) {
        log::warn("early lighting: {}", error);
    }
}

void LevelScene::bind_cloud_shadows(
    const renderer::Shader& shader, const renderer::FrameInput& input, bool world_view
) const {
    const int shape = shader.uniform("cloud_shadow_shape");

    // A shader without cloud shadows has nothing to bind.
    if (shape < 0) {
        return;
    }

    const auto& clouds = input.cloud_shadows;
    const auto& travel = m_sun_cascades.travel_direction;

    const float strength =
        world_view && m_sun_ready && travel[2] <= 0.f ? clouds.effective_strength() : 0.f;
    shader.set(shape, clouds.minimum, clouds.maximum, clouds.scale, strength);

    // No cloud shadow this frame, so the motion uniforms are not needed.
    if (strength <= 0.f) {
        return;
    }

    const float angle = clouds.direction * 0.01745329252f;
    const auto seconds = static_cast<float>(input.cloud_seconds);
    const float drift = seconds * clouds.speed;

    shader.set(
        "cloud_shadow_motion",
        std::cos(angle) * drift,
        std::sin(angle) * drift,
        seconds * clouds.undulation
    );
    shader.set("cloud_shadow_to_sun", -travel[0], -travel[1], -travel[2]);
}
}  // namespace openrac::scene
