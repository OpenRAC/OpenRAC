// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <array>
#include <optional>

namespace openrac::lighting {

// Authored rectangles may each emit in both hemispheres.
inline constexpr unsigned kMaximumAuthoredAreaLights = 64;
inline constexpr float kDefaultCeilingLightClearance = .75f;

// Placement and radiance of one ceiling-light environment, in world units and linear RGB.
struct CeilingLightSettings {
    float ceiling_limit = 12;    // Maximum downward radiance, preserving hue.
    float ceiling_strength = 1;  // Fraction of the approximate mood reference supplied by ceilings.
    float half_extent = 1.5f;    // Rectangle half-edge length.
    float separation = 6;        // Minimum centre spacing in the deck plane.
    float max_height = 32;       // Maximum floor-to-ceiling search distance.
    std::optional<std::array<float, 3>> colour;  // Explicit linear RGB mood reference.
    float intensity = 1;                         // Multiplier on the desired ceiling illumination.
    float downward_scale = 1;                    // Downward radiance relative to the fitted light.
    float upward_scale = 0;                      // Back-face radiance relative to the fitted light.
    float min_clearance = kDefaultCeilingLightClearance;
    float downward_offset = 0;  // Legacy minimum extra travel into the room.

    bool operator==(const CeilingLightSettings&) const = default;
};

}  // namespace openrac::lighting
