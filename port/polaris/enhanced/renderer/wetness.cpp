// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The hero's wetness (wetness.h): the session settings, the wet mesh data, and the pass that wets
// and dries it.

#include "polaris/enhanced/renderer/wetness.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "common/log.h"
#include "common/stats.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/enhanced/renderer/water.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"

namespace openrac::enhanced {
namespace {
struct Vertex {
    std::array<float, 4> position{};
    std::array<unsigned, 4> joints{};
    std::array<float, 4> weights{};
};

static_assert(sizeof(Vertex) == 48);
// The debug view and the session's material settings behind wetness.h's free functions, which the
// viewer and the scene call; set by those functions.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): state of wetness.h's free functions
std::atomic<bool> g_debug{false};
std::mutex g_material_mutex;
WetnessMaterialSettings g_material;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the first and last vertex the indices of `model` use; ~0 and 0 when it has none.
std::array<unsigned, 2> vertex_range(const scene::LevelData& level, unsigned model) {
    unsigned first = ~0u;
    unsigned last = 0;

    // Find the vertex range the hero's model uses.
    for (const auto& primitive : level.models[model].primitives) {
        // Each index of the primitive.
        for (unsigned n = 0; n < primitive.index_count; ++n) {
            auto index = level.indices.at(primitive.first_index + n);

            first = std::min(first, index);
            last = std::max(last, index);
        }
    }

    return {first, last};
}

// Copies the vertices of `model` into `data`, from its vertex `first`.
void copy_hero_vertices(
    const scene::LevelData& level, unsigned model, unsigned first, std::vector<Vertex>& data
) {
    // Copy the hero's vertices into the wetness buffer.
    for (const auto& primitive : level.models[model].primitives) {
        // Each index of the primitive.
        for (unsigned n = 0; n < primitive.index_count; ++n) {
            const unsigned index = level.indices[primitive.first_index + n];
            const auto& v = level.vertices[index];
            auto& out = data[index - first];

            std::copy_n(v.position, 3, out.position.begin());
            out.position[3] = 1;
            std::copy_n(v.joints, 4, out.joints.begin());
            std::copy_n(v.weights, 4, out.weights.begin());
        }
    }
}
}  // namespace

WetnessMaterialSettings wetness_material_settings() {
    const std::lock_guard lock(g_material_mutex);

    return g_material;
}

void set_wetness_material_settings(WetnessMaterialSettings settings) {
    const auto bounded = [](float value, float low, float high, float fallback) {
        return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
    };
    const WetnessMaterialSettings defaults;

    settings.diffuse_scale = bounded(settings.diffuse_scale, 0, 1, defaults.diffuse_scale);
    settings.specular_strength =
        bounded(settings.specular_strength, 0, 4, defaults.specular_strength);
    settings.dry_roughness = bounded(settings.dry_roughness, .08f, 1, defaults.dry_roughness);
    settings.wet_roughness = bounded(settings.wet_roughness, .08f, 1, defaults.wet_roughness);
    settings.reflectivity = bounded(settings.reflectivity, 0, .16f, defaults.reflectivity);
    const std::lock_guard lock(g_material_mutex);

    g_material = settings;
}

bool wetness_debug_view() {
    return g_debug.load();
}

void set_wetness_debug_view(bool value) {
    g_debug.store(value);
}

HeroWetness::~HeroWetness() {
    release();
}

void HeroWetness::create_update() {
    using namespace renderer::gpu;
    const std::array<float, 4> empty{};

    m_dummy.make(
        {.width = 1, .height = 1, .format = Format::Rgba32Float, .sampler = kNearest},
        bytes_of(empty)
    );
    const auto source = recipe_sources::wetness();
    std::string error;

    // A failed build leaves the hero dry.
    if (!m_update.build_compute("Ratchet surface wetness", source, error)) {
        log::warn("Ratchet wetness unavailable: {}", error);
    }
}

void HeroWetness::load(const scene::LevelData& level) {
    release();

    // Wetness needs enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return;
    }

    std::vector<Vertex> data(1);
    const auto found = level.moby_classes.find(0);

    // The hero is moby class 0 with its own model.
    if (found != level.moby_classes.end() && !found->second.second
        && found->second.first < level.models.size()) {
        m_model = found->second.first;
        const auto range = vertex_range(level, m_model);
        const unsigned first = range[0];
        const unsigned last = range[1];

        // The range must be in the vertex list and under 131072 vertices.
        if (first != ~0u && last < level.vertices.size() && last - first < 131072) {
            m_first = first;
            m_count = last - first + 1;
            data.resize(m_count);
            copy_hero_vertices(level, m_model, first, data);
        }
    }

    m_vertices.write(renderer::gpu::bytes_of(data), renderer::gpu::Usage::Static);
    const std::vector<float> dry(data.size());

    m_state.write(renderer::gpu::bytes_of(dry), renderer::gpu::Usage::Stream);
    create_update();
}

void HeroWetness::bind_update_buffers() const {
    renderer::gpu::use_storage(0, m_vertices);
    renderer::gpu::use_storage(1, m_state);
    // Valid fallback descriptors also cover a missing water material without any CPU contact test.
    renderer::gpu::use_storage(6, m_vertices);
    renderer::gpu::use_storage(7, m_vertices);
    renderer::gpu::use_texture(12, m_dummy);
    renderer::gpu::use_texture(14, m_dummy);
}

void HeroWetness::set_update_uniforms(
    bool water, unsigned palette, bool reset, float dt, const renderer::Mat4& model
) const {
    m_update.set("contact_enabled", water ? 1 : 0);
    m_update.set("water_coast_map", 12);
    m_update.set("water_wave_map", 14);
    m_update.set("palette_texture", 1);
    renderer::gpu::use_texture(1, palette);
    m_update.set("vertex_count", int(m_count));
    m_update.set("palette_base", m_palette);
    m_update.set("reset_history", reset ? 1 : 0);
    m_update.set("dry_amount", dt / 20.f);
    m_update.set("hero_model", model);
}

void HeroWetness::prepare(
    const renderer::FrameInput& input, unsigned palette, const std::optional<scene::Instance>& hero
) {
    // Without enhanced water the hero dries and starts afresh.
    if (!input.enhanced_water) {
        m_active = false;
        m_reset = true;
        return;
    }

    // Wetness needs the hero's model with a palette and a built pass.
    if (!hero || hero->model != m_model || hero->palette < 0 || !palette || !m_count
        || !m_update.id()) {
        m_active = false;
        return;
    }

    m_active = true;
    m_palette = hero->palette;

    // One update per frame, unless reset or the hero changed.
    if (m_frame == input.frame && !m_reset && m_identity == hero->temporal_id) {
        return;
    }

    const bool reset =
        m_reset || m_frame == ~0ull || input.frame < m_frame || m_identity != hero->temporal_id;
    const float dt =
        reset
            ? 0.f
            : float(double(std::min<std::uint64_t>(input.frame - m_frame, 3600)) / input.tick_rate);
    const stats::Scope timing("Ratchet wetness", stats::kGpu);

    m_update.use();
    bind_update_buffers();
    const std::uint64_t vertex_bytes = std::uint64_t{m_count} * sizeof(Vertex);

    std::vector<WaterBufferUse> uses{
        {m_vertices.id(), vertex_bytes, renderer::graph::Access::Read},
        {m_state.id(), std::uint64_t{m_count} * sizeof(float), renderer::graph::Access::ReadWrite}
    };
    const bool water = bind_water_contact(m_update, uses);

    set_update_uniforms(water, palette, reset, dt, hero->matrix);
    // Wetness can first update inside a depth or shadow callback, with preserved per-vertex history.
    const auto recorded = water_compute_pass("Ratchet wetness", uses, [&] {
        renderer::gpu::dispatch((m_count + 63) / 64, 1);
    });

    // A failed recording is an error.
    if (!recorded) {
        throw std::runtime_error(recorded.error().message);
    }

    m_frame = input.frame;
    m_identity = hero->temporal_id;
    m_reset = false;
}

void HeroWetness::bind(const renderer::Shader& shader) const {
    bind(shader, wetness_material_settings());
}

void HeroWetness::bind(
    const renderer::Shader& shader, const WetnessMaterialSettings& settings
) const {
    shader.set("hero_wetness_enabled", m_active ? 1 : 0);
    shader.set("hero_wetness_first", int(m_first));
    shader.set("hero_wetness_count", int(m_count));
    shader.set("hero_wetness_palette", m_palette);
    shader.set("hero_wetness_debug", g_debug.load() ? 1 : 0);
    bind_material(shader, settings);

    // The state buffer is bound when it exists.
    if (m_state.id() != 0) {
        renderer::gpu::use_storage(9, m_state);
    }
}

void HeroWetness::bind_model(const renderer::Shader& shader, unsigned model) const {
    shader.set("hero_wetness_enabled", m_active && model == m_model ? 1 : 0);
}

void HeroWetness::bind_material(
    const renderer::Shader& shader, const WetnessMaterialSettings& settings
) const {
    shader.set(
        "hero_wetness_material",
        settings.diffuse_scale,
        settings.specular_strength,
        settings.dry_roughness,
        settings.wet_roughness
    );
    shader.set("hero_wetness_f0", settings.reflectivity);
}

void HeroWetness::release() {
    m_update.release();

    m_vertices.release();
    m_state.release();
    m_dummy.release();
    m_first = m_count = 0;
    m_model = ~0u;
    m_palette = -1;
    m_frame = ~0ull;
    m_identity = 0;
    m_active = false;
    m_reset = true;
}
}  // namespace openrac::enhanced
