// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow volumes of shadow_volume.h: each capsule's outline across the light, as a prism.

#include "polaris/features/effects/shadow_volume.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace openrac::renderer {
namespace {
// Returns `a` plus `b` times `scale`.
Vec3 add(Vec3 a, Vec3 b, float scale = 1) {
    // One axis at a time.
    for (int i = 0; i < 3; ++i) {
        a[i] += scale * b[i];
    }

    return a;
}

// Returns whether every coordinate of `v` is a finite number.
bool finite(Vec3 v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}

// A point on the plane across the extrusion, in its `u` and `v` axes.
using Point = std::array<float, 2>;

// Returns twice the signed area of `a`, `b`, `c`: positive when they turn counter-clockwise.
float turn(Point a, Point b, Point c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

// Returns the convex hull of `p`, counter-clockwise without repeated points (the monotone
// chain); empty when fewer than three distinct points are left.
std::vector<Point> hull(std::vector<Point> p) {
    std::sort(p.begin(), p.end());
    p.erase(std::unique(p.begin(), p.end()), p.end());

    // Fewer than three distinct points enclose nothing.
    if (p.size() < 3) {
        return {};
    }

    std::vector<Point> out;

    // The lower half of the hull, left to right.
    for (const auto& v : p) {
        // A point that does not turn counter-clockwise from the last two is not on the hull.
        while (out.size() >= 2 && turn(out[out.size() - 2], out.back(), v) <= 0) {
            out.pop_back();
        }

        out.push_back(v);
    }

    const auto lower = out.size();

    // The upper half, right to left, back toward the first point.
    for (std::size_t i = p.size() - 1; i-- > 0;) {
        // The same test, without reaching back into the lower half.
        while (out.size() > lower && turn(out[out.size() - 2], out.back(), p[i]) <= 0) {
            out.pop_back();
        }

        out.push_back(p[i]);
    }

    out.pop_back();

    return out;
}

// The extrusion's unit direction `d` and two unit axes `u`, `v` across it.
struct CastAxes {
    Vec3 d;  // Along the extrusion.
    Vec3 u;  // Across it.
    Vec3 v;  // Across it, square to `u`.
};

// One end of a capsule: its centre, radius and segment count.
struct CapsuleEnd {
    Vec3 p;        // The centre.
    float radius;  // The radius.
    int segments;  // Above 0 a round end of that many points (3 to 64); else a flat one.
};

// Returns whether a capsule has finite ends and some radius, so it casts a shadow.
bool casts(const ShadowCapsule& c) {
    return finite(c.a) && finite(c.b) && std::isfinite(c.radius_a) && std::isfinite(c.radius_b)
           && !(c.radius_a < 0 || c.radius_b < 0 || std::max(c.radius_a, c.radius_b) <= 0);
}

// Adds an end's outline points across the extrusion to `points`: two at its sides along `side`
// for a flat end, a ring of 3 to 64 for a round one.
void add_end(std::vector<Point>& points, const CastAxes& axes, Vec3 side, const CapsuleEnd& end) {
    const int n = end.segments > 0 ? std::clamp(end.segments, 3, 64) : 2;

    // A flat end gives two points at its sides; a round end gives a ring of 3 to 64 points.
    for (int i = 0; i < n; ++i) {
        Vec3 q;

        // Segments of zero or less make a flat end.
        if (end.segments <= 0) {
            q = add(end.p, side, i == 0 ? end.radius : -end.radius);
        } else {
            const float angle =
                2 * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(n);
            q =
                add(add(end.p, axes.u, end.radius * std::cos(angle)),
                    axes.v,
                    end.radius * std::sin(angle));
        }

        points.push_back({dot(q, axes.u), dot(q, axes.v)});
    }
}

// Returns the outline across the extrusion of the capsule from `a` to `b` with `c`'s radii and
// segments; `delta` is the capsule's own length and direction, before its ends were moved.
std::vector<Point> capsule_outline(
    const ShadowCapsule& c, Vec3 a, Vec3 b, Vec3 delta, const CastAxes& axes
) {
    Vec3 side = normalize(cross(axes.d, delta));

    // A capsule along the extrusion has no side of its own; any axis across it will do.
    if (dot(side, side) < 0.5f) {
        side = axes.u;
    }

    std::vector<Point> points;

    add_end(points, axes, side, {a, c.radius_a, c.segments_a});
    add_end(points, axes, side, {b, c.radius_b, c.segments_b});

    return hull(std::move(points));
}

// Adds a closed prism's triangles to `triangles`: its two caps `near` and `far` as fans, wound
// opposite ways, and two triangles per side.
void add_prism(
    std::vector<Vec3>& triangles, const std::vector<Vec3>& near, const std::vector<Vec3>& far
) {
    const auto tri = [&](Vec3 a, Vec3 b, Vec3 c) {
        triangles.insert(triangles.end(), {a, b, c});
    };

    // The two caps as fans, wound opposite ways as the two ends of one closed prism.
    for (std::size_t i = 1; i + 1 < near.size(); ++i) {
        tri(near[0], near[i + 1], near[i]);
        tri(far[0], far[i], far[i + 1]);
    }

    // The sides: two triangles per outline edge.
    for (std::size_t i = 0; i < near.size(); ++i) {
        const auto j = (i + 1) % near.size();

        tri(near[i], near[j], far[j]);
        tri(near[i], far[j], far[i]);
    }
}

// Adds capsule `c`'s shadow volume to `triangles`: its outline swept along `extrusion`, or
// between the receiver planes `heights`.
void cast_capsule(
    std::vector<Vec3>& triangles,
    const ShadowCapsule& c,
    const CastAxes& axes,
    Vec3 extrusion,
    std::optional<std::array<float, 2>> heights
) {
    Vec3 a = c.a;
    Vec3 b = c.b;
    const Vec3 delta = add(b, a, -1);

    // A negative segment count moves that end along the capsule by count/256 of its length.
    if (c.segments_a < 0) {
        a = add(a, delta, static_cast<float>(c.segments_a) / 256.0f);
    }

    // The same for the other end, moved the other way.
    if (c.segments_b < 0) {
        b = add(b, delta, -static_cast<float>(c.segments_b) / 256.0f);
    }

    const auto outline = capsule_outline(c, a, b, delta, axes);

    // An outline of fewer than three points encloses nothing, so the capsule casts nothing.
    if (outline.size() < 3) {
        return;
    }

    const Vec3& d = axes.d;
    const float start = std::min(dot(a, d) - c.radius_a, dot(b, d) - c.radius_b);
    std::vector<Vec3> near;
    std::vector<Vec3> far;

    // Each outline point gives one edge of the prism, from its near cap to its far cap.
    for (const auto& p : outline) {
        const Vec3 q = add(add(Vec3{}, axes.u, p[0]), axes.v, p[1]);
        const auto origin = add(q, d, start);

        // With receiver planes the prism runs between them; else for the extrusion's length.
        if (heights) {
            // Both ends of every ray meet the moby's upper and lower receiver planes (seen in
            // game code: 0x228520).
            near.push_back(add(origin, d, ((*heights)[1] - origin[2]) / d[2]));
            far.push_back(add(origin, d, ((*heights)[0] - origin[2]) / d[2]));
        } else {
            near.push_back(origin);
            far.push_back(add(origin, extrusion));
        }
    }

    add_prism(triangles, near, far);
}

}  // namespace

std::vector<Vec3> shadow_volumes(
    std::span<const ShadowCapsule> capsules,
    Vec3 extrusion,
    std::optional<std::array<float, 2>> heights
) {
    std::vector<Vec3> triangles;

    // A zero or broken extrusion has no direction to cast along.
    if (!finite(extrusion) || dot(extrusion, extrusion) < 1.0e-8f) {
        return triangles;
    }

    // Receiver planes must be finite and in order, and the extrusion must point down to reach them.
    if (heights
        && (!std::isfinite((*heights)[0]) || !std::isfinite((*heights)[1])
            || (*heights)[0] >= (*heights)[1] || extrusion[2] >= -1e-5f)) {
        return triangles;
    }

    const Vec3 d = normalize(extrusion);
    const Vec3 u = normalize(cross(std::fabs(d[2]) < 0.9f ? Vec3{0, 0, 1} : Vec3{1, 0, 0}, d));
    const CastAxes axes{d, u, cross(d, u)};

    // Each capsule is cast on its own: its outline across the extrusion, swept into a prism.
    for (const auto& c : capsules) {
        // A capsule with a broken end or no radius casts nothing.
        if (!casts(c)) {
            continue;
        }

        cast_capsule(triangles, c, axes, extrusion, heights);
    }

    return triangles;
}
}  // namespace openrac::renderer
