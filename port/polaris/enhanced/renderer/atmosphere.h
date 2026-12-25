// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The enhanced atmosphere: its session settings, its GPU pass, and the effect material that adds it
// to liquids and particles.

#pragma once
#include <array>
#include <memory>
#include <string>

#include "polaris/core/settings/atmosphere_settings.h"
#include "polaris/core/shader.h"
#include "polaris/features/effects/effects.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {
struct Rgba8Image;
}

namespace openrac::scene {
class LevelScene;
}

namespace openrac::enhanced {
// The fog and sky scattering controls.
using renderer::AtmosphereSettings;

// The fog volumes with density, packed for the transport shader: up to eight.
struct FogVolumes {
    std::array<float, 32> centres{};  // Centre and radius of each.
    std::array<float, 32> media{};    // Colour and density of each.
    int count = 0;                    // Volumes in use.
};

// Returns the session's settings, or with `profile`, that level profile with any edits made to it.
AtmosphereSettings atmosphere_settings(
    const std::shared_ptr<const AtmosphereSettings>& profile = {}
);
// Clamps `value` and stores it as the session's settings, or with `profile`, as edits to that
// profile.
void set_atmosphere_settings(
    AtmosphereSettings value, const std::shared_ptr<const AtmosphereSettings>& profile = {}
);
// Puts the session's settings back to their defaults and drops profile edits.
void reset_atmosphere_settings();

// Froxel fog and sky scattering for one level. Only the render thread uses it.
class Atmosphere {
public:
    Atmosphere() = default;
    // Frees the GPU resources.
    ~Atmosphere();
    Atmosphere(const Atmosphere&) = delete;
    Atmosphere& operator=(const Atmosphere&) = delete;
    // Returns the mesh fragment shader `source` with the fog applied.
    static std::string fragment_source(std::string source);
    // Returns the GLSL that samples the fog volume.
    static std::string sampling_source();
    // Uploads the level's `sky_panorama` and keeps its settings `profile`.
    void load(
        const renderer::Rgba8Image& sky_panorama,
        std::shared_ptr<const AtmosphereSettings> profile = {}
    );
    // Returns true when the fog is on at the settings' quality, or `fallback_quality` when unset.
    bool wanted(renderer::VolumetricQuality fallback_quality) const;
    // Fills the fog volume for the frame, with the level's fog `colour` and range `fog`.
    void prepare(
        const scene::LevelScene&,
        const renderer::FrameInput&,
        const renderer::RenderTarget&,
        const std::array<float, 4>& colour,
        const std::array<float, 4>& fog,
        bool enabled
    );
    // Binds the fog volume to a mesh shader.
    void bind(const renderer::Shader&) const;
    // Draws the scattered sky behind the scene.
    void draw_sky(const renderer::RenderTarget&);
    // Frees the GPU resources.
    void release();

private:
    // Creates the light buffer, its texel view and the stand-in depth texture.
    void create_objects();
    // Uploads the blurred `sky_panorama` as the fog's colour source, when it is valid.
    void upload_sky_panorama(const renderer::Rgba8Image& sky_panorama);
    // Clears a grid buffer that held fog, so the shader sees none.
    void clear_grid();
    // Leaves the volume with one froxel without fog.
    void write_empty_volume();
    // Returns the transport shader for `volume_count` volumes, built on first use; null when the
    // build fails, which keeps the original fog for the session.
    renderer::Shader* transport_shader(int volume_count);
    // Sizes the grid buffer for a new grid. Returns false when it does not fit the device.
    bool resize_grid(int width, int height, int slices);
    // Sets the grid and camera uniforms of `compute`.
    void set_view_uniforms(
        const renderer::Shader& compute,
        const scene::LevelScene& scene,
        const renderer::FrameInput& input
    ) const;
    // Sets the fog medium uniforms of `compute`: colours, height, scattering and volumes.
    void set_medium_uniforms(
        const renderer::Shader& compute,
        const AtmosphereSettings& controls,
        const std::array<float, 4>& colour,
        const std::array<float, 4>& fog,
        const FogVolumes& volumes
    );
    // Runs the transport pass over the grid. Returns false when its graph cannot run.
    bool dispatch_transport(int width, int height, int slices);
    // Builds the sky shader on first use. Returns false, turning the sky fog off, when it fails.
    bool build_sky();
    // Sets the target and the blend state of the sky pass.
    void set_sky_state(const renderer::RenderTarget& target) const;
    // The level's settings; null for the session's.
    std::shared_ptr<const AtmosphereSettings> m_profile;
    // Volume compute, without and with local volumes.
    std::array<renderer::Shader, 2> m_compute;
    renderer::Shader m_sky;                 // Sky shader.
    renderer::gpu::TexelBuffer m_volume;    // Each froxel's light and fog.
    renderer::gpu::Texture m_dummy_depth;   // Stands in for the shadow maps that are missing.
    renderer::gpu::Texture m_sky_panorama;  // Made only for a level that has one.
    // Fog volume size in froxels.
    int m_width = 0, m_height = 0, m_slices = 0;
    // Fog drawn this frame, a failed build, and sky drawn this frame.
    bool m_active = false, m_failed = false, m_sky_active = false;
    renderer::Mat4 m_view = renderer::identity();  // View of the frame.
    // Viewport for the shaders.
    std::array<float, 4> m_screen{};
    float m_far = 750;  // Fog distance.
};

// Wrap an existing liquid material, or ordinary world particles, without changing their blend.
std::unique_ptr<renderer::EffectMaterial> atmosphere_material(
    scene::LevelScene&, std::unique_ptr<renderer::EffectMaterial> material = {}
);
}  // namespace openrac::enhanced
