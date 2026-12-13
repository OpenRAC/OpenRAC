// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Fit local GI grids to supported receiver footprints without growing their allocation budget.

#include <algorithm>
#include <limits>

#include "common/profiler.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/room_layout.h"

namespace openrac::lighting::bake_detail {
namespace {
// Preserve the fitted walls and blend apron while spending spare budget on a narrow cross-section.
ProbeGrid refine_cross_section(
    ProbeGrid best, const ProbeGrid& source, std::span<const Float3> receivers, float clearance
) {
    // Narrow corridors may use a thinner grid.
    if (clearance <= 1.5f * source.spacing[0]) {
        Float3 lo{INFINITY, INFINITY, 0};
        Float3 hi{-INFINITY, -INFINITY, 0};

        // Bound the receivers in the grid's frame.
        for (auto p : receivers) {
            p = best.frame.to_local(p);

            // Per axis.
            for (unsigned a = 0; a < 2; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }

        // Try each horizontal axis.
        for (unsigned a = 0; a < 2; ++a) {
            const float width = hi[a] - lo[a];
            const float length = hi[1 - a] - lo[1 - a];

            // Only long, narrow spans.
            if (width >= 2 * source.spacing[a] || length <= 4 * source.spacing[1 - a]
                || length <= 3 * width) {
                continue;
            }

            auto refined = best;

            refined.spacing[a] *= .5f;
            refined.dimensions[a] = (refined.dimensions[a] - 1) * 2 + 1;

            // Keep a grid with no more probes.
            if (refined.probe_count() <= source.probe_count()) {
                best = refined;
            }
        }
    }

    return best;
}

// The floors inside a grid and the floor nearest its centre.
struct GridReceivers {
    unsigned nearest = 0;           // Floor nearest the centre.
    std::vector<Float3> receivers;  // Floors inside the grid.
};

// Finds the floors inside `source`, whose far corner is `maximum`, and the one nearest `centre`.
GridReceivers grid_receivers(
    const ProbeGrid& source,
    std::span<const EnvironmentFloorSample> floors,
    Float3 maximum,
    Float3 centre
) {
    auto inside = [&](Float3 p) {
        // Check each axis.
        for (unsigned a = 0; a < 3; ++a) {
            // Outside fails.
            if (p[a] < source.origin[a] - .001f || p[a] > maximum[a] + .001f) {
                return false;
            }
        }

        return true;
    };
    GridReceivers result;
    auto& nearest = result.nearest;
    auto& receivers = result.receivers;

    float distance = std::numeric_limits<float>::infinity();

    // Find the floors inside the grid.
    for (unsigned a = 0; a < floors.size(); ++a) {
        const auto p = floors[a].position;
        const auto delta = add(p, mul(centre, -1));

        // Keep the nearest.
        if (dot(delta, delta) < distance) {
            nearest = a;
            distance = dot(delta, delta);
        }

        // Inside floors are receivers.
        if (inside(p)) {
            receivers.push_back(p);
        }
    }

    return result;
}

// Returns `source` in `frame`, padded a full cell around `receivers`, keeping its vertical
// envelope up to `top`.
ProbeGrid grid_in_frame(
    const ProbeGrid& source, ProbeFrame frame, const std::vector<Float3>& receivers, float top
) {
    Float3 lo{INFINITY, INFINITY, source.origin[2]};
    Float3 hi{-INFINITY, -INFINITY, top};

    // Bound the receivers.
    for (auto p : receivers) {
        p = frame.to_local(p);

        // Per axis.
        for (unsigned a = 0; a < 2; ++a) {
            lo[a] = std::min(lo[a], p[a]);
            hi[a] = std::max(hi[a], p[a]);
        }
    }

    ProbeGrid candidate = source;

    candidate.frame = frame;

    // Pad each axis.
    for (unsigned a = 0; a < 2; ++a) {
        // A full interpolation cell around every required receiver keeps boundary fading
        // away from the supported floor and its walls.
        lo[a] -= candidate.spacing[a];
        hi[a] += candidate.spacing[a];
        candidate.dimensions[a] =
            std::max(2u, unsigned(std::ceil((hi[a] - lo[a]) / candidate.spacing[a])) + 1);
    }

    candidate.origin = frame.to_world(lo);

    return candidate;
}

}  // namespace

ProbeGrid fit_room_grid(
    const ProbeGrid& source,
    const BakeScene& /*scene*/,
    std::span<const EnvironmentFloorSample> floors,
    const RoomLayout& layout,
    bool refine_corridors
) {
    const profiling::Zone timing("Fit room probe grid");

    // Without floors, keep the source.
    if (floors.empty()) {
        return source;
    }

    Float3 maximum = source.origin;
    Float3 centre = source.origin;

    // The far corner per axis.
    for (unsigned a = 0; a < 3; ++a) {
        maximum[a] += source.spacing[a] * float(source.dimensions[a] - 1);
        centre[a] = (source.origin[a] + maximum[a]) * .5f;
    }

    const auto [nearest, receivers] = grid_receivers(source, floors, maximum, centre);

    // Fewer than three receivers keep the source.
    if (receivers.size() < 3) {
        return source;
    }

    // The planner has already extended confirmed interiors to their ceilings. Keep that
    // original vertical envelope exactly; wall vertices and outdoor roofs cannot raise it here.
    auto best = source;
    const auto oriented = layout.frame(floors, layout.owners[nearest], centre);

    // Try the oriented frame and the default one.
    for (auto frame : {oriented, ProbeFrame{}}) {
        const auto candidate = grid_in_frame(source, frame, receivers, maximum[2]);

        // Keep the grid with fewer probes.
        if (candidate.probe_count() < best.probe_count()) {
            best = candidate;
        }
    }

    // Corridors may refine their cross-section.
    if (refine_corridors) {
        best = refine_cross_section(best, source, receivers, layout.clearance[nearest]);
    }

    best.validate();

    return best;
}
}  // namespace openrac::lighting::bake_detail
