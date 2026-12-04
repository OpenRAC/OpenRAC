// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <array>
#include <optional>

#include "renderer/settings/volumetric_settings.h"

namespace openrac::renderer {
struct AtmosphereVolume {
    std::array<float, 4> centre_radius{0, 0, 0, 8};
    std::array<float, 4> colour_density{.65f, .7f, .75f, 0};
};

struct AtmosphereSettings {
    std::optional<VolumetricQuality> quality;
    bool enabled = true;
    bool skybox_colour = false;
    float haze = 1;
    float height_density = 0;
    float base_height = 0;
    float height_falloff = .1f;
    float depth_falloff = 0;
    float distance = 750;
    float sun_strength = .15f;
    float anisotropy = .3f;
    float jitter_size = 1;
    std::array<AtmosphereVolume, 8> volumes{};
};
}  // namespace openrac::renderer
