// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The water ripples that the game's projectiles push as they fly through water: one impulse per
// projectile, from where it was last frame to where it is now. The profile names the classes.
#pragma once
#include <algorithm>

#include "game/common/profile.h"
#include "polaris/features/effects/water_impulse.h"

namespace openrac::frontend {
// CPU capture only: the worker never dereferences game objects or borrows game RAM.
// Appends to `impulses` one sweep per projectile of `current` that the profile lists and that was
// in `previous` too, up to renderer::kWaterImpulseLimit in all.
inline void water_projectile_impulses(
    const host::GameProfile& profile,
    std::span<const host::LiveMoby> current,
    std::span<const host::LiveMoby> previous,
    std::vector<renderer::WaterImpulse>& impulses
) {
    // Each projectile alive this frame, until the renderer's limit is reached.
    for (const auto& moby : current) {
        // The renderer takes no more impulses than its limit.
        if (impulses.size() >= renderer::kWaterImpulseLimit) {
            break;
        }

        const auto parameters = profile.water_projectile(moby.class_id);

        // Only the classes the profile lists as water projectiles push water.
        if (!parameters) {
            continue;
        }

        const auto old = std::find_if(previous.begin(), previous.end(), [&](const auto& before) {
            return before.address == moby.address && before.class_id == moby.class_id;
        });

        // The same moby in the same slot last frame gives the start of the sweep.
        if (old == previous.end()) {
            continue;  // No sweep from an unrelated spawn/slot.
        }

        renderer::WaterImpulse impulse;

        // The translation is elements 12 to 14 of the column-major matrix.
        for (unsigned axis = 0; axis < 3; ++axis) {
            impulse.from[axis] = old->matrix[12 + axis];
            impulse.to[axis] = moby.matrix[12 + axis];
        }

        impulse.radius = (*parameters)[0];
        impulse.strength = (*parameters)[1];

        // The renderer rejects a sweep with a bad radius, strength or position.
        if (!renderer::valid_water_impulse(impulse)) {
            continue;
        }

        float moved = 0;

        // The squared distance the projectile moved since last frame.
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float d = impulse.to[axis] - impulse.from[axis];

            moved += d * d;
        }

        // Under 0.001 units, or over 64 units (4096 squared), is no sweep.
        if (moved < 1e-6f || moved > 4096) {
            continue;  // Stationary poses and teleports do not kick water.
        }

        // A short sweep pushes less: full strength once it covers its own radius.
        impulse.strength *= std::min(1.f, std::sqrt(moved) / impulse.radius);
        impulses.push_back(impulse);
    }
}
}  // namespace openrac::frontend
