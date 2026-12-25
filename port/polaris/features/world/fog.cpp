// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-engine/src/game_camera.rs
// and crates/rc-engine/src/tie_lod.rs: ISC License, Copyright (c) 2026 ReRAC contributors.

#include "polaris/features/world/fog.h"

#include <algorithm>

namespace openrac::renderer::world {

std::optional<std::array<float, 4>> scene_fog_params(
    float near_dist, float far_dist, float near_intensity, float far_intensity
) {
    const float range = far_dist - near_dist;

    // A zero or negative fog range has no line, and a far intensity of 255 fogs nothing.
    if (!(range > 0.0f) || far_intensity >= 255.0f) {
        return std::nullopt;
    }

    const float slope = (far_intensity - near_intensity) / range;
    const float offset = (near_intensity * far_dist - far_intensity * near_dist) / range;

    return std::array<float, 4>{
        slope, offset, far_intensity, std::max(near_intensity, far_intensity)
    };
}

}  // namespace openrac::renderer::world
