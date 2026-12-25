// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The coarse test of whether an object touches the water, used to start impulse waves.

#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>

#include "polaris/features/effects/water_impulse.h"

namespace openrac::enhanced {
// Where an impulse touches the water.
struct WaterImpulseContact {
    int body;              // Water body it touches.
    renderer::Vec3 point;  // Point of contact.
};

namespace water_contact_detail {
// A sweep and the reach of its coarse query.
struct Sweep {
    const renderer::WaterImpulse& impulse;  // The impulse swept.
    renderer::Vec3 delta;                   // From its start to its end.
    float length_squared;                   // Squared length of `delta`.
    float reach;                            // Distance from the sweep that touches a cell.
    int footprint;                          // Cells looked at around each step.
};

// Returns true when the bounds of `body`, grown by the sweep's reach, miss the sweep.
inline bool sweep_misses(const Sweep& sweep, const std::array<float, 4>* body) {
    const auto& impulse = sweep.impulse;
    const int width = int(body[1][3]);
    const int height = int(body[2][3]);
    bool outside = false;

    // Skip bodies whose bounds, grown by the reach, miss the sweep.
    for (unsigned axis = 0; axis < 2; ++axis) {
        const float lo = body[0][axis] - sweep.reach;
        const float hi = body[0][axis] + float(axis == 0 ? width : height) * .5f + sweep.reach;

        outside |= std::max(impulse.from[axis], impulse.to[axis]) < lo
                   || std::min(impulse.from[axis], impulse.to[axis]) > hi;
    }

    return outside;
}

// Returns the centre of cell (cx, cy) of `body` when it is wet and within the sweep's reach.
inline std::optional<renderer::Vec3> cell_contact(
    const Sweep& sweep,
    const std::array<float, 4>* body,
    std::span<const std::array<float, 4>> coast,
    int cx,
    int cy
) {
    const auto& impulse = sweep.impulse;
    const auto& delta = sweep.delta;
    const int width = int(body[1][3]);
    const auto at = std::size_t(body[3][3]) + std::size_t(cy * width + cx);

    // Only wet cells count.
    if (at >= coast.size() || coast[at][0] < .5f) {
        return std::nullopt;
    }

    const renderer::Vec3 point{
        body[0][0] + (float(cx) + .5f) * .5f,
        body[0][1] + (float(cy) + .5f) * .5f,
        coast[at][0] - 512.f
    };
    float along = 0;

    // How far along the sweep the cell lies.
    for (unsigned axis = 0; axis < 3; ++axis) {
        along += (point[axis] - impulse.from[axis]) * delta[axis];
    }

    along = sweep.length_squared > 1e-6f ? std::clamp(along / sweep.length_squared, 0.f, 1.f) : 0;
    float distance = 0;

    // Squared distance from the cell to the sweep.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float d = point[axis] - impulse.from[axis] - delta[axis] * along;

        distance += d * d;
    }

    // The cell is a contact within reach.
    if (distance <= sweep.reach * sweep.reach) {
        return point;
    }

    return std::nullopt;
}

// Returns the first contact among the cells of `body` around cell (x, y), row by row.
inline std::optional<renderer::Vec3> footprint_contact(
    const Sweep& sweep,
    const std::array<float, 4>* body,
    std::span<const std::array<float, 4>> coast,
    int x,
    int y
) {
    const int width = int(body[1][3]);
    const int height = int(body[2][3]);
    const int footprint = sweep.footprint;

    // Rows of the footprint inside the grid.
    for (int cy = std::max(y - footprint, 0); cy <= std::min(y + footprint, height - 1); ++cy) {
        // Columns of the footprint inside the grid.
        for (int cx = std::max(x - footprint, 0); cx <= std::min(x + footprint, width - 1); ++cx) {
            const auto point = cell_contact(sweep, body, coast, cx, cy);

            // The first wet cell within reach is the contact.
            if (point) {
                return point;
            }
        }
    }

    return std::nullopt;
}
}  // namespace water_contact_detail

// Conservative coarse-cell query: activation only. Exact swept contact stays on the GPU.
inline std::optional<WaterImpulseContact> water_impulse_contact(
    std::span<const std::array<float, 4>> bodies,
    std::span<const std::array<float, 4>> coast,
    const renderer::WaterImpulse& impulse
) {
    // An invalid impulse touches nothing.
    if (!renderer::valid_water_impulse(impulse)) {
        return std::nullopt;
    }

    renderer::Vec3 delta{};
    float length_squared = 0;

    // The sweep's direction and squared length.
    for (unsigned axis = 0; axis < 3; ++axis) {
        delta[axis] = impulse.to[axis] - impulse.from[axis];
        length_squared += delta[axis] * delta[axis];
    }

    const int steps =
        std::clamp(int(std::ceil(std::max(std::abs(delta[0]), std::abs(delta[1])) / .5f)), 1, 128);
    const int footprint = int(std::ceil(impulse.radius / .5f)) + 1;

    const float reach =
        impulse.radius + .36f;  // Half a coarse cell's diagonal; never misses thin sweeps.
    const water_contact_detail::Sweep sweep{impulse, delta, length_squared, reach, footprint};

    // Test each body.
    for (std::size_t b = 0; b < bodies.size() / 5; ++b) {
        const auto* body = bodies.data() + b * 5;

        // The sweep misses the body.
        if (water_contact_detail::sweep_misses(sweep, body)) {
            continue;
        }

        // Step along the sweep, looking at the cells around each step.
        for (int step = 0; step <= steps; ++step) {
            const float t = float(step) / float(steps);
            const int x = int(std::floor((impulse.from[0] + delta[0] * t - body[0][0]) / .5f));
            const int y = int(std::floor((impulse.from[1] + delta[1] * t - body[0][1]) / .5f));
            const auto point = water_contact_detail::footprint_contact(sweep, body, coast, x, y);

            // The first wet cell within reach is the contact.
            if (point) {
                return WaterImpulseContact{int(b), *point};
            }
        }
    }

    return std::nullopt;
}

}  // namespace openrac::enhanced
