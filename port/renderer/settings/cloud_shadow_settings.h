// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Per-level defaults and live tuning for projected sunlight attenuation.

#pragma once

namespace openrac::renderer {

// The cloud shadows' tuning.
struct CloudShadowSettings {
    bool enabled = false;     // Whether cloud shadows are drawn.
    float speed = .16f;       // Noise-space units per second.
    float direction = 35.f;   // Degrees from +X towards +Y in the ground plane.
    float undulation = .08f;  // Undulation speed, 0 to 1.
    float scale = .035f;      // Inverse world units.
    float minimum = 0.f;      // Least light let through, 0 to 1.
    float maximum = 1.f;      // Most light let through, 0 to 1.
    float strength = .9f;     // Shadow strength when enabled.

    // Returns the strength, or 0 when the shadows are off.
    [[nodiscard]] float effective_strength() const { return enabled ? strength : 0.f; }

    bool operator==(const CloudShadowSettings&) const = default;
};
}  // namespace openrac::renderer
