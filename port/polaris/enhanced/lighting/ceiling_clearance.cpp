// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Surface intervals within a padded fixture footprint, queried using the bake scene.

#include "polaris/enhanced/lighting/ceiling_clearance.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"

namespace openrac::lighting::bake_detail {

// Distance is zero within a projected interval and grows linearly away from its endpoints.
float FixtureClearanceField::first_clear(float offset, float min_clearance) const {
    for (const auto& interval : surfaces) {
        if (interval.first - min_clearance >= offset) {
            break;
        }

        offset = std::max(offset, interval.last + min_clearance);
    }

    return offset;
}

namespace {
struct ClearanceFieldQuery {
    const Scene& scene;
    Float3 origin;
    std::array<Float3, 3> axes;
    Float2 footprint;
    float clearance;
    float first;
    float last;
    FixtureClearanceField field;
};

// Clip against one side of the footprint. Each plane adds at most one vertex to a convex polygon.
using Polygon = std::array<Float3, 7>;

std::size_t clip(Polygon& polygon, std::size_t count, unsigned axis, float sign, float extent) {
    Polygon clipped{};
    std::size_t next = 0;
    auto previous = polygon[count - 1];
    float from = sign * previous[axis] - extent;

    for (std::size_t i = 0; i < count; ++i) {
        const auto current = polygon[i];
        const float to = sign * current[axis] - extent;

        if ((from < 0) != (to < 0)) {
            clipped[next++] =
                add(previous, mul(add(current, mul(previous, -1)), from / (from - to)));
        }

        if (to < 0) {
            clipped[next++] = current;
        }

        previous = current;
        from = to;
    }

    polygon = clipped;
    return next;
}

// Project each triangle portion within the padded footprint onto the fixture's travel axis.
// Offsets farther than the search can reach need no entry in the field.
void add_surface_interval(ClearanceFieldQuery& query, const BakeTriangle& triangle) {
    Polygon polygon{};
    std::size_t count = 3;

    for (std::size_t i = 0; i < count; ++i) {
        const auto delta = add(triangle.vertices[i], mul(query.origin, -1));

        for (unsigned axis = 0; axis < 3; ++axis) {
            polygon[i][axis] = dot(delta, query.axes[axis]);
        }
    }

    for (unsigned axis = 0; axis < 2; ++axis) {
        for (const float sign : {-1.f, 1.f}) {
            count = clip(polygon, count, axis, sign, query.footprint[axis]);
            if (count == 0) {
                return;
            }
        }
    }

    float first = polygon[0][2];
    float last = first;

    for (std::size_t i = 1; i < count; ++i) {
        first = std::min(first, polygon[i][2]);
        last = std::max(last, polygon[i][2]);
    }

    if (first - query.clearance < query.last && last + query.clearance > query.first) {
        query.field.surfaces.push_back({first, last});
    }
}

bool clearance_triangle(RTCPointQueryFunctionArguments* arguments) {
    auto& query = *static_cast<ClearanceFieldQuery*>(arguments->userPtr);
    const auto index = query.scene.triangle_ids[arguments->geomID][arguments->primID];

    add_surface_interval(query, query.scene.input.triangles[index]);

    return false;
}

}  // namespace

FixtureClearanceField fixture_clearance_field(
    const Scene& scene,
    const BakeAreaEmitter& fixture,
    float clearance,
    FixtureClearanceField::Interval travel
) {
    const auto& [first, last] = travel;
    const auto& axis_u = fixture.axis_u;
    const auto& axis_v = fixture.axis_v;
    const auto normal = unit(cross(axis_u, axis_v));
    const auto right = unit(axis_u);
    const auto forward = cross(normal, right);

    const Float3 extents{
        std::sqrt(dot(axis_u, axis_u)) + std::abs(dot(axis_v, right)) + clearance,
        std::abs(dot(axis_v, forward)) + clearance,
        (last - first) * .5f + clearance
    };
    const auto centre = add(fixture.position, mul(normal, (first + last) * .5f));

    ClearanceFieldQuery field_query{
        scene,
        fixture.position,
        {right, forward, normal},
        {extents[0], extents[1]},
        clearance,
        first,
        last,
        {}
    };
    RTCPointQuery query{centre[0], centre[1], centre[2], 0, std::sqrt(dot(extents, extents))};
    RTCPointQueryContext context;

    rtcInitPointQueryContext(&context);
    rtcPointQuery(scene.handle, &query, &context, clearance_triangle, &field_query);
    std::ranges::sort(field_query.field.surfaces, {}, &FixtureClearanceField::Interval::first);

    return std::move(field_query.field);
}

std::vector<Float3> authored_warnings(const Scene& acceleration, float clearance) {
    std::vector<Float3> warnings;

    for (const auto& light : acceleration.input.area_emitters) {
        if (std::ranges::find(warnings, light.position) != warnings.end()) {
            continue;
        }

        const auto field = fixture_clearance_field(acceleration, light, clearance, {0, 0});

        if (field.first_clear(0, clearance) != 0) {
            warnings.push_back(light.position);
        }
    }

    return warnings;
}

}  // namespace openrac::lighting::bake_detail
