// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The atmosphere's settings: haze, height fog, scattered sunlight and up to eight local fog
// volumes, with the volumetric quality they are drawn at (volumetric_settings.h). The renderer owns
// the type; the level (polaris/features/scene/level.cpp) and the enhanced atmosphere
// (polaris/enhanced/renderer/atmosphere.h) use it.

#pragma once

#include <array>
#include <optional>

#include "polaris/core/settings/volumetric_settings.h"

namespace openrac::renderer {
// A local fog volume: a sphere with a fog colour and density of its own.
struct AtmosphereVolume {
    std::array<float, 4> centre_radius{0, 0, 0, 8};           // Centre x, y, z and radius.
    std::array<float, 4> colour_density{.65f, .7f, .75f, 0};  // Fog colour RGB and density.
};

// The atmosphere's tuning: haze, height fog, scattered sunlight and local fog volumes.
struct AtmosphereSettings {
    std::optional<VolumetricQuality> quality;   // The volumetric quality, when set.
    bool enabled = true;                        // Whether the atmosphere is drawn.
    bool skybox_colour = false;                 // Fog takes the blurred sky's colour.
    float haze = 1;                             // Authored haze, 0 to 4.
    float height_density = 0;                   // Height fog density.
    float base_height = 0;                      // Height fog base, in world units.
    float height_falloff = .1f;                 // How fast height fog thins upwards.
    float depth_falloff = 0;                    // Thins fog along the view ray; 0: none.
    float distance = 750;                       // Fog range, in world units.
    float sun_strength = .15f;                  // Scattered sunlight's strength.
    float anisotropy = .3f;                     // Scattering directionality.
    float jitter_size = 1;                      // Sun-shadow sample spread in a froxel, 0 to 1.
    std::array<AtmosphereVolume, 8> volumes{};  // The local fog volumes.
};
}  // namespace openrac::renderer
