// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Owns the optional hero fur map and vertex selection used by coverage diagnostics.

#include "polaris/enhanced/renderer/fur.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

#include "common/log.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/gpu/slots.h"

namespace openrac::enhanced {
namespace {
// Scene samplers through 25 are reserved by existing lighting, water and attachment bindings.
constexpr unsigned kFurUnit = 26;
constexpr unsigned kDetailUnit = 27;

// Session-only diagnostics are shared by the UI and render worker.
std::atomic<FurDebug>& debug_state() {
    static std::atomic<FurDebug> debug{FurDebug::Off};

    return debug;
}

// Uploads a linear UNORM data map; no colour-space conversion or retail texture modification.
void upload_map(renderer::gpu::Texture& texture, const renderer::Rgba8Image& map, bool mipmapped) {
    using namespace renderer::gpu;
    Sampler sampler = kLinearRepeat;

    // Detail maps are seen from afar too.
    if (mipmapped) {
        sampler.reduced = Filter::Smooth;
    }

    texture
        .make({.width = map.width, .height = map.height, .sampler = sampler}, bytes_of(map.pixels));
}

// Returns the largest finite extent of `surface` along an axis, or `extent` when that is larger.
float body_extent(const scene::LevelData& level, const FurSurface& surface, float extent) {
    // Each axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        float low = std::numeric_limits<float>::max();
        float high = -low;

        // The surface's extent along the axis.
        for (unsigned vertex = 0; vertex < surface.count; ++vertex) {
            const float p = level.vertices[surface.first + vertex].position[axis];

            low = std::min(low, p);
            high = std::max(high, p);
        }

        // The body extent is the largest finite one.
        if (std::isfinite(high - low)) {
            extent = std::max(extent, high - low);
        }
    }

    return extent;
}
}  // namespace

FurDebug fur_debug_view() {
    return debug_state().load();
}

void set_fur_debug_view(FurDebug view) {
    debug_state() = view >= FurDebug::Off && view <= FurDebug::DetailNormals ? view : FurDebug::Off;
}

HeroFur::~HeroFur() {
    release();
}

void HeroFur::create_maps(const scene::LevelData& level, const FurProfile& profile) {
    // A complete fallback descriptor also covers levels without the hero model.
    auto map =
        m_surface
            ? make_fur_map(
                  level, level.models[m_surface->model].primitives[m_surface->primitive], profile
              )
            : renderer::Rgba8Image(1, 1);

    // A map that failed to build turns the fur off.
    if (!map.width || !map.height) {
        m_surface.reset();
        map = renderer::Rgba8Image(1, 1);
    }

    upload_map(m_map, map, false);
    auto detail = m_surface ? make_fur_detail_map(map) : renderer::Rgba8Image(1, 1);

    // Without fur the detail map is one flat texel.
    if (!m_surface) {
        detail.set_texel(0, 0, renderer::rgba(128, 128, 128, 255));
    }

    upload_map(m_detail, detail, true);
}

void HeroFur::load(const scene::LevelData& level, const FurProfile& profile) {
    release();

    // Fur needs enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return;
    }

    m_surface = identify_fur_surface(level, profile);

    // Which body took the detail, for checking a game's profile against its export.
    if (m_surface) {
        log::info(
            "fur detail: {} of {} body vertices ({} profile)",
            std::count(m_surface->vertices.begin(), m_surface->vertices.end(), 1u),
            m_surface->count,
            profile.game
        );
        const auto& primitive = level.models[m_surface->model].primitives[m_surface->primitive];

        m_first_index = primitive.first_index;
        m_index_count = primitive.index_count;

        // Authored meshes use different units; a coat fraction must follow the body's scale.
        m_body_extent = body_extent(level, *m_surface, m_body_extent);
    }

    create_maps(level, profile);
    const std::vector<unsigned> empty{0};
    const auto& vertices = m_surface ? m_surface->vertices : empty;

    m_vertices.write(renderer::gpu::bytes_of(vertices), renderer::gpu::Usage::Static);
}

void HeroFur::prepare(const std::optional<scene::Instance>& hero, const renderer::Vec3& eye) {
    m_palette = hero && m_surface && hero->model == m_surface->model ? hero->palette : -1;
    m_eye_distance = 0;

    // The squared distance from the eye to the hero.
    if (hero) {
        // Per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float delta = hero->matrix[12 + axis] - eye[axis];

            m_eye_distance += delta * delta;
        }

        m_eye_distance = std::sqrt(m_eye_distance);
    }
}

void HeroFur::bind(const renderer::Shader& shader) const {
    bind(shader, fur_material_settings());
}

void HeroFur::bind(const renderer::Shader& shader, const FurMaterialSettings& settings) const {
    const auto location = shader.uniform("hero_fur_debug");

    // Velocity variants consume eligibility without the colour diagnostic uniform.
    if (shader.uniform("hero_fur_palette") < 0) {
        return;
    }

    shader.set(location, int(fur_debug_view()));
    bind_material(shader, settings);
    shader.set("hero_fur_palette", m_palette);
    shader.set("hero_fur_first", m_surface ? int(m_surface->first) : 0);
    shader.set("hero_fur_count", m_surface ? int(m_surface->count) : 0);
    shader.set("hero_fur_map", int(kFurUnit));
    shader.set("hero_fur_detail", int(kDetailUnit));
    renderer::gpu::use_storage(10, m_vertices);
    renderer::gpu::use_texture(kFurUnit, m_map);
    renderer::gpu::use_texture(kDetailUnit, m_detail);
    bind_shell(shader, 0);
}

void HeroFur::bind_material(
    const renderer::Shader& shader, const FurMaterialSettings& settings
) const {
    shader.set("hero_fur_environment_strength", settings.environment_strength);
    shader.set(
        "hero_fur_detail_enabled",
        settings.enabled && (settings.strength > 0 || settings.contrast > 0) ? 1 : 0
    );
    shader.set(
        "hero_fur_detail_parameters",
        settings.strength,
        settings.contrast,
        settings.fade_distance * .5f,
        settings.fade_distance
    );
    shader.set(
        "hero_fur_lighting_enabled",
        settings.lighting_enabled && (settings.highlight > 0 || settings.scattering > 0) ? 1 : 0
    );
    shader.set(
        "hero_fur_lighting_parameters",
        settings.highlight,
        settings.softness,
        settings.directionality,
        settings.scattering
    );
}

void HeroFur::bind_model(
    const renderer::Shader& shader, std::uint32_t model, const FurMaterialSettings& settings
) const {
    // Programs without hero fur need no binding.
    if (shader.uniform("hero_fur_palette") < 0) {
        return;
    }

    // Only the hero's model gets fur.
    if (hero_model(model)) {
        shader.set("hero_fur_debug", int(fur_debug_view()));
        bind_material(shader, settings);
        shader.set("hero_fur_shell_enabled", fur_material_settings().shells_enabled ? 1 : 0);
        return;
    }

    shader.set("hero_fur_debug", 0);
    shader.set("hero_fur_detail_enabled", 0);
    shader.set("hero_fur_lighting_enabled", 0);
    shader.set("hero_fur_shell_enabled", 0);
}

int HeroFur::shell_layers(std::uint32_t model, std::uint32_t first, std::uint32_t count) const {
    // Unknown layouts, non-player bodies and original rendering never grow a coat.
    if (!renderer::enhanced_rendering_available() || !m_surface || m_palette < 0
        || model != m_surface->model || first != m_first_index || count != m_index_count
        || m_body_extent <= 0) {
        return 0;
    }

    const auto settings = fur_material_settings();

    // Shells need to be on, have length, and the eye near enough.
    if (!settings.shells_enabled || settings.shell_length <= 0
        || m_eye_distance >= settings.shell_distance) {
        return 0;
    }

    return settings.shell_layers;
}

void HeroFur::bind_shell(const renderer::Shader& shader, int layer) const {
    const auto settings = fur_material_settings();

    shader.set("hero_fur_shell_enabled", settings.shells_enabled ? 1 : 0);
    shader.set("hero_fur_shell", float(layer) / float(settings.shell_layers + 1));
    shader.set("hero_fur_shell_distance", m_eye_distance);
    shader.set(
        "hero_fur_shell_parameters",
        settings.shell_length * m_body_extent,
        settings.shell_density,
        settings.shell_distance * .5f,
        settings.shell_distance
    );
}

void HeroFur::release() {
    m_vertices.release();
    m_map.release();
    m_detail.release();
    m_palette = -1;
    m_first_index = m_index_count = 0;
    m_eye_distance = 0;
    m_surface.reset();
    m_body_extent = 0;
}
}  // namespace openrac::enhanced
