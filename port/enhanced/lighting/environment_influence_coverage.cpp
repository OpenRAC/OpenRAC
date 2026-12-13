// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Extends the reflection captures' influence volumes upwards over floor columns they already cover,
// so tall rooms stay inside a capture.

#include <algorithm>
#include <cmath>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/environment_bake.h"

namespace openrac::lighting {
namespace {
using bake_detail::Scene;

// Each floor's receiver point and the top of its column.
struct FloorColumns {
    std::vector<Float3> receivers;  // Receiver point above each floor.
    std::vector<Float3> tops;       // Roof, or outdoor height, above each floor.
};

// Finds each floor's receiver point and column top.
FloorColumns floor_columns(
    const BakeScene& collision,
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings
) {
    float maximum_z = -INFINITY;

    // Find the highest vertex.
    for (const auto& triangle : collision.triangles) {
        // Each corner.
        for (const auto& p : triangle.vertices) {
            maximum_z = std::max(maximum_z, p[2]);
        }
    }

    const float outdoor_height = settings.traversal.player_height * 12;

    FloorColumns result;
    auto& receivers = result.receivers;
    auto& tops = result.tops;

    // Find each floor's top.
    for (const auto& floor : floors) {
        auto p = floor.position;

        p[2] += std::max(.05f, settings.ray_bias * 2);
        const auto roof = scene.trace(
            p, {0, 0, 1}, settings.ray_bias, std::max(outdoor_height, maximum_z - p[2] + 1)
        );
        const float top = roof.hit.geomID != RTC_INVALID_GEOMETRY_ID
                              ? p[2] + roof.ray.tfar
                              : floor.position[2] + outdoor_height;
        p[2] = floor.position[2] + std::min(1.25f, settings.traversal.player_height * .5f);
        receivers.push_back(p);
        p[2] = top;
        tops.push_back(p);
    }

    return result;
}

// True when `p` is inside `v`, `margin` in from its faces.
bool inside(const EnvironmentInfluence& v, Float3 p, float margin = 0) {
    p = v.frame.to_local(p);

    // Check each axis.
    for (unsigned k = 0; k < 3; ++k) {
        // Outside the margin fails.
        if (p[k] < v.minimum[k] + margin || p[k] > v.maximum[k] - margin) {
            return false;
        }
    }

    return true;
}

// Grows one influence region over the column tops of the floors it holds.
struct RegionGrowth {
    const EnvironmentInfluence original;  // The region as fitted.
    EnvironmentInfluence full;            // The region over every supported top.
    std::vector<unsigned> support;        // Dry floors it holds.
    std::vector<unsigned> foreign;        // Floors outside it.

    // Finds the floors `original` holds.
    RegionGrowth(
        const EnvironmentInfluence& region,
        std::span<const EnvironmentFloorSample> floors,
        const FloorColumns& columns
    )
        : original(region),
          full(region) {
        const auto& receivers = columns.receivers;

        // Find the floors it holds.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // Only those inside.
            if (inside(original, receivers[f])) {
                // Dry floors support growth.
                if (!floors[f].underwater) {
                    support.push_back(f);
                }
            } else {
                foreign.push_back(f);
            }
        }
    }

    // Keep the fitted horizontal domain: only lift columns which were already supported, never
    // use the whole island's axis-aligned bounds.
    void grow_full(const FloorColumns& columns) {
        const auto& tops = columns.tops;

        // Grow over each supported top.
        for (auto f : support) {
            const auto p = original.frame.to_local(tops[f]);

            // Per axis.
            for (unsigned k = 0; k < 3; ++k) {
                full.minimum[k] = std::min(full.minimum[k], p[k] - .75f);
                full.maximum[k] = std::max(full.maximum[k], p[k] + .75f);
            }
        }
    }

    // Returns `original` grown a `fraction` of the way to `full`.
    [[nodiscard]] EnvironmentInfluence candidate(float fraction) const {
        auto v = original;

        // Interpolate each axis.
        for (unsigned k = 0; k < 3; ++k) {
            v.minimum[k] += (full.minimum[k] - original.minimum[k]) * fraction;
            v.maximum[k] += (full.maximum[k] - original.maximum[k]) * fraction;
        }

        return v;
    }

    // Allow a small blend apron but prevent a tilted expansion from engulfing another
    // room/storey. Existing overlap consumes no budget.
    [[nodiscard]] bool acceptable(
        const EnvironmentInfluence& v, const FloorColumns& columns
    ) const {
        const auto& receivers = columns.receivers;
        const unsigned allowance = unsigned(support.size() / 20);

        unsigned extra = 0;

        // Count the foreign floors it takes in.
        for (auto f : foreign) {
            // Too many fails.
            if (inside(v, receivers[f], .25f) && ++extra > allowance) {
                return false;
            }
        }

        return true;
    }

    // Returns the largest growth that takes in few foreign floors.
    [[nodiscard]] EnvironmentInfluence grown(const FloorColumns& columns) const {
        // Take the full growth when it works.
        if (acceptable(full, columns)) {
            return full;
        }

        float lo = 0;
        float hi = 1;

        // Otherwise bisect fourteen times.
        for (unsigned iteration = 0; iteration < 14; ++iteration) {
            const float mid = (lo + hi) * .5f;

            // Keep the larger working size.
            if (acceptable(candidate(mid), columns)) {
                lo = mid;
            } else {
                hi = mid;
            }
        }

        return candidate(lo);
    }
};
}  // namespace

void extend_environment_influence_coverage(
    const BakeScene& collision,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    std::span<EnvironmentInfluence> influences
) {
    const Scene scene(collision);
    const auto columns = floor_columns(collision, scene, floors, settings);

    // Grow each region.
    for (auto& region : influences) {
        RegionGrowth growth(region, floors, columns);

        // Regions without support are skipped.
        if (growth.support.empty()) {
            continue;
        }

        growth.grow_full(columns);
        region = growth.grown(columns);
    }
}
}  // namespace openrac::lighting
