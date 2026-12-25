// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The wet coat on the hero after water: its session settings and the GPU state that tracks it.

#pragma once
#include <cstdint>
#include <optional>

#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/features/scene/level.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::enhanced {
// Session-only material tuning, shared safely between the UI and render worker.
struct WetnessMaterialSettings {
    float diffuse_scale = .28f;   // Darkening of wet diffuse.
    float specular_strength = 1;  // Strength of the wet highlight.
    float dry_roughness = .50f;   // Roughness when dry.
    float wet_roughness = .34f;   // Roughness when wet.
    float reflectivity = .0632f;  // Reflectance of the water film.
};

// Returns the session's wetness settings.
WetnessMaterialSettings wetness_material_settings();
// Replaces the session's wetness settings.
void set_wetness_material_settings(WetnessMaterialSettings settings);

// Returns true when the wetness debug view is on.
bool wetness_debug_view();
// Turns the wetness debug view on or off.
void set_wetness_debug_view(bool enabled);

// Persistent surface samples: only the GPU computes contact and wet/dry history.
class HeroWetness {
public:
    // Holds no GPU resources until first used.
    HeroWetness() = default;
    // Frees the GPU resources.
    ~HeroWetness();
    // Owns GPU objects, so it is neither copied nor moved.
    HeroWetness(const HeroWetness&) = delete;
    HeroWetness& operator=(const HeroWetness&) = delete;
    HeroWetness(HeroWetness&&) = delete;
    HeroWetness& operator=(HeroWetness&&) = delete;
    // Finds the hero's body in `level` and makes its sample buffers.
    void load(const scene::LevelData& level);
    // Frees the GPU resources.
    void release();
    // Updates the wetness of the `hero` drawn with `palette` for this frame.
    void prepare(
        const renderer::FrameInput& input,
        unsigned palette,
        const std::optional<scene::Instance>& hero
    );
    // Binds the wetness buffers to `shader`.
    void bind(const renderer::Shader& shader) const;
    // Binds cached material response without changing the GPU wetness history.
    void bind(const renderer::Shader& shader, const WetnessMaterialSettings& settings) const;

    // Any model but the hero's draws with wetness off, so its pipelines carry no wet coat.
    void bind_model(const renderer::Shader& shader, unsigned model) const;

    // Updates optical uniforms without changing wetness history or rebinding its storage.
    void bind_material(
        const renderer::Shader& shader, const WetnessMaterialSettings& settings
    ) const;

private:
    // Creates the stand-in texture and builds the update; a failed build leaves the hero dry.
    void create_update();
    // Binds the vertex and state buffers and the stand-in maps for the update.
    void bind_update_buffers() const;
    // Sets the update's uniforms: water contact, the hero's `palette` and `model`, a history
    // `reset` and the drying over `dt` seconds.
    void set_update_uniforms(
        bool water, unsigned palette, bool reset, float dt, const renderer::Mat4& model
    ) const;
    renderer::Shader m_update;         // Update compute shader.
    renderer::gpu::Buffer m_vertices;  // The body's vertices, as the update reads them.
    renderer::gpu::Buffer m_state;     // How wet each of them is.
    renderer::gpu::Texture m_dummy;    // Stands in for the water's maps.
    // First vertex, vertex count and model of the hero's body.
    unsigned m_first = 0, m_count = 0, m_model = ~0u;
    int m_palette = -1;  // Hero's palette; -1 when not drawn.
    // Frame last updated, and the hero it was for.
    std::uint64_t m_frame = ~0ull, m_identity = 0;
    // True when drawn this frame, and when the history must restart.
    bool m_active = false, m_reset = true;
};
}  // namespace openrac::enhanced
