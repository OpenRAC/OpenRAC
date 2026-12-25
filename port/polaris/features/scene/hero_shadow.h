// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Ratchet's shadow map: whether the hero is in the air (read from game memory), and the small
// orthographic view along the main light that his shadow is drawn from. Pure arithmetic; the
// level renderer draws the map (level_shadows.cpp, prepare_hero_shadow).

#pragma once
#include <cstdint>
#include <optional>
#include <span>

#include "polaris/core/math.h"
#include "polaris/features/scene/shadow_transition.h"

namespace openrac::scene {
// The hero's shadow view: the matrix his map is drawn and read with, and its light direction.
struct HeroShadowProjection {
    renderer::Mat4 matrix = renderer::identity();  // World to the map's clip space.
    renderer::Vec3 direction{0, 0, -1};            // light travel direction
    renderer::Vec3 receiver_up{0, 0, 1};           // Local up at the caster.
};

// Reports airborne after three consecutive game updates; landing clears it immediately.
// The collision/ground-probe update maintains air_frames at Hero+0x30E in Ratchet & Clank
// (Hero+0x34E in Going Commando), including the zero-vertical-speed jump apex. 0x30A is not
// jump state.
std::optional<bool> hero_airborne(
    std::span<const std::uint8_t> ram, std::uint32_t hero, std::uint32_t air_frames = 0x30E
);
// Builds the separate map with eased progress from sunlight (0) to local down (1).
// Nonfinite centres or progress throw; finite progress outside [0,1] is clamped.
HeroShadowProjection hero_shadow_projection(
    renderer::Vec3 centre,
    renderer::Vec3 main_direction,
    float airborne_blend,
    const std::optional<renderer::Vec3>& gravity_centre = std::nullopt
);

// Returns the view for the ship's shadow map in space: centred on `centre`, wide enough for a
// ship of `radius`, along the light `direction` (straight down when it has no length).
renderer::Mat4 ship_shadow_projection(
    renderer::Vec3 centre, float radius, renderer::Vec3 direction
);

// Advances a cubic ease-out from the current value to either target over 0.2 seconds.
// The scene retains `transition`; its value drives both direction and receiver darkening.
// Invalid clocks, missing history and long gaps initialise directly at the target.
[[nodiscard]] float hero_shadow_blend(bool airborne, double seconds, ShadowTransition& transition);
}  // namespace openrac::scene
