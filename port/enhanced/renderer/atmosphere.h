// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once
#include <array>
#include <memory>
#include <string>

#include "renderer/effects/effects.h"
#include "renderer/gl/shader.h"
#include "renderer/settings/atmosphere_settings.h"

namespace openrac::renderer {
struct Rgba8Image;
}

namespace openrac::scene {
class LevelScene;
}

namespace openrac::enhanced {
using renderer::AtmosphereSettings;
AtmosphereSettings atmosphere_settings(
    const std::shared_ptr<const AtmosphereSettings>& profile = {}
);
void set_atmosphere_settings(
    AtmosphereSettings value, const std::shared_ptr<const AtmosphereSettings>& profile = {}
);
void reset_atmosphere_settings();

class Atmosphere {
public:
    Atmosphere() = default;
    ~Atmosphere();
    Atmosphere(const Atmosphere&) = delete;
    Atmosphere& operator=(const Atmosphere&) = delete;
    static std::string fragment_source(std::string source);
    static std::string sampling_source();
    void load(
        const renderer::Rgba8Image& sky_panorama,
        std::shared_ptr<const AtmosphereSettings> profile = {}
    );
    bool wanted(renderer::VolumetricQuality fallback_quality) const;
    void prepare(
        const scene::LevelScene&,
        const renderer::FrameInput&,
        const renderer::RenderTarget&,
        const std::array<float, 4>& colour,
        const std::array<float, 4>& fog,
        bool enabled
    );
    void bind(const renderer::Shader&) const;
    void draw_sky(const renderer::RenderTarget&);
    void release();

private:
    std::shared_ptr<const AtmosphereSettings> m_profile;
    std::array<renderer::Shader, 2> m_compute;
    renderer::Shader m_sky;
    unsigned m_buffer = 0, m_texture = 0, m_vao = 0, m_dummy_depth = 0;
    unsigned m_sky_panorama = 0;
    int m_width = 0, m_height = 0, m_slices = 0;
    bool m_active = false, m_failed = false, m_sky_active = false;
    renderer::Mat4 m_view = renderer::identity();
    std::array<float, 4> m_screen{};
    float m_far = 750;
};

// Wrap an existing liquid material, or ordinary world particles, without changing their blend.
std::unique_ptr<renderer::EffectMaterial> atmosphere_material(
    scene::LevelScene&, std::unique_ptr<renderer::EffectMaterial> material = {}
);
}  // namespace openrac::enhanced
