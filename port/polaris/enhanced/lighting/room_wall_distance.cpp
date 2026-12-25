// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The distance from a point to the nearest wall at its height (room_distance_field.h), found with
// an Embree point query over the scene's cross-section.

#include <array>

#include "polaris/enhanced/lighting/bake_material.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/room_distance_field.h"

namespace openrac::lighting::bake_detail {
namespace {
struct SectionPoint {
    Float3 p;
    Float2 uv;
};

struct Query {
    const Scene& scene;
    Float3 position;
    Float3 up;
    float height;
    RoomWallDistance result;
};

// Intersect a triangle with the query's horizontal plane, retaining barycentric coordinates
// so alpha cutouts use the same material mask as ray traversal.
unsigned section(
    const BakeTriangle& triangle, Float3 up, float height, std::array<SectionPoint, 3>& points
) {
    constexpr std::array<Float2, 3> kUv{Float2{0, 0}, Float2{1, 0}, Float2{0, 1}};

    const std::array distances{
        dot(triangle.vertices[0], up) - height,
        dot(triangle.vertices[1], up) - height,
        dot(triangle.vertices[2], up) - height,
    };

    // Point-query candidates can be entirely above or below this cross-section.
    if (std::ranges::all_of(distances, [](float d) { return d >= 1e-5f; })
        || std::ranges::all_of(distances, [](float d) { return d <= -1e-5f; })) {
        return 0;
    }

    // A triangle lying in the plane has no section.
    if (std::ranges::all_of(distances, [](float distance) { return std::abs(distance) < 1e-5f; })) {
        return 0;
    }

    unsigned count = 0;

    auto append = [&](SectionPoint p) {
        // Skip points already added.
        for (unsigned i = 0; i < count; ++i) {
            const auto d = add(points[i].p, mul(p.p, -1));

            // A repeat is dropped.
            if (dot(d, d) < 1e-10f) {
                return;
            }
        }

        // Keep up to the limit.
        if (count < points.size()) {
            points[count++] = p;
        }
    };

    // Cut each edge at the height.
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned next = (i + 1) % 3;
        const auto a = triangle.vertices[i];
        const auto b = triangle.vertices[next];
        const float da = distances[i];
        const float db = distances[next];

        // Corners on the plane are added.
        if (std::abs(da) < 1e-5f) {
            append({a, kUv[i]});
        }

        // Edges that cross the plane add their crossing.
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
            const float t = da / (da - db);

            append(
                {add(a, mul(add(b, mul(a, -1)), t)),
                 {kUv[i][0] + t * (kUv[next][0] - kUv[i][0]),
                  kUv[i][1] + t * (kUv[next][1] - kUv[i][1])}}
            );
        }
    }

    return count;
}

bool closest_section(RTCPointQueryFunctionArguments* args) {
    auto& query = *static_cast<Query*>(args->userPtr);
    const auto& scene = query.scene;
    const auto& triangle = scene.input.triangles[scene.triangle_ids[args->geomID][args->primID]];
    std::array<SectionPoint, 3> points;
    const unsigned count = section(triangle, query.up, query.height, points);

    // No section, no hit.
    if (!count) {
        return false;
    }

    bool changed = false;

    // Each pair of section points.
    for (unsigned a = 0; a < count; ++a) {
        // Each later point.
        for (unsigned b = a; b < count; ++b) {
            const auto d = add(points[b].p, mul(points[a].p, -1));
            const float squared = dot(d, d);

            const float t =
                squared > 1e-12f
                    ? std::clamp(
                          dot(add(query.position, mul(points[a].p, -1)), d) / squared, 0.f, 1.f
                      )
                    : 0;
            const auto p = add(points[a].p, mul(d, t));
            const auto offset = add(query.position, mul(p, -1));
            const float distance = std::sqrt(dot(offset, offset));

            // Points past the radius are skipped.
            if (distance >= args->query->radius) {
                continue;
            }

            // Cut-out texels are skipped.
            if (args->geomID == 1) {
                const auto u = points[a].uv[0] + t * (points[b].uv[0] - points[a].uv[0]);
                const auto v = points[a].uv[1] + t * (points[b].uv[1] - points[a].uv[1]);

                if (material_opacity(scene.input, triangle, u, v) < triangle.alpha_cutoff) {
                    continue;
                }
            }

            query.result = {distance, p, true};
            args->query->radius = distance;
            changed = true;
        }
    }

    return changed;
}
}  // namespace

RoomWallDistance room_wall_distance(const Scene& scene, Float3 position, float radius, Float3 up) {
    Query query{scene, position, up, dot(position, up), {radius}};

    // A zero radius finds nothing.
    if (radius == 0) {
        return query.result;
    }

    RTCPointQuery point{position[0], position[1], position[2], 0, radius};
    RTCPointQueryContext context;

    rtcInitPointQueryContext(&context);
    rtcPointQuery(scene.handle, &point, &context, closest_section, &query);

    return query.result;
}
}  // namespace openrac::lighting::bake_detail
