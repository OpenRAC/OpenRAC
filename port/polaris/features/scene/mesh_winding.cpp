// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// mesh_winding.h's repair: corners are joined across UV and material seams, triangles are
// grouped into components by shared edges, and each component is turned to face outward (a
// closed shell, by signed volume) or along its authored normals (an open surface).

#include "polaris/features/scene/mesh_winding.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "polaris/features/scene/level.h"

namespace openrac::scene {
namespace {
// The identity of a mesh corner: its position's bits, its packed joints and its four weights' bits.
using CornerKey = std::array<std::uint32_t, 8>;

// Returns the bits of `value`, with -0 folded into 0 so the two match as one corner.
std::uint32_t float_key(float value) {
    return value == 0.f ? 0u : std::bit_cast<std::uint32_t>(value);
}

// Returns the key that joins the corners of different triangles into one shared corner.
CornerKey corner_key(const Vertex& vertex) {
    // Cross UV and material seams, but keep coincident vertices that animate differently apart.
    CornerKey key{};

    // The position's three coordinates come first.
    for (unsigned i = 0; i < 3; ++i) {
        key[i] = float_key(vertex.position[i]);
    }

    // Only joints with a weight count, so an unused joint slot does not split a corner.
    for (unsigned i = 0; i < 4; ++i) {
        // A zero weight leaves its joint and weight slots at 0.
        if (vertex.weights[i] != 0.f) {
            key[3] |= std::uint32_t(vertex.joints[i]) << (i * 8);
            key[4 + i] = float_key(vertex.weights[i]);
        }
    }

    return key;
}

// Hashes a CornerKey for the corner map.
struct CornerHash {
    std::size_t operator()(const CornerKey& key) const noexcept {
        std::size_t hash = 0;

        // Mixes each word in turn into the hash, with the golden ratio constant to spread the bits.
        for (const auto word : key) {
            hash ^= word + std::size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
        }

        return hash;
    }
};

// One triangle's use of an edge.
struct EdgeUse {
    // The triangle that uses the edge.
    std::size_t face = 0;
    // True when the triangle walks the edge from its lower corner to its higher one.
    bool ascending = false;
};

// An edge between two corners and the triangles that use it.
struct Edge {
    // The first two triangles that use the edge; more make it non-manifold.
    std::array<EdgeUse, 2> uses{};
    // How many triangles use the edge, counted past two.
    unsigned count = 0;
};

// Returns the key of the edge between corners `a` and `b`, the same in either direction.
std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    return (std::uint64_t{std::min(a, b)} << 32) | std::max(a, b);
}

// What the repair knows of one triangle.
struct Face {
    // The triangle's three corners, as numbers in the corner map.
    std::array<std::uint32_t, 3> corners{};
    // 1 when the triangle must flip to agree with its component's first one, 0 when not, -1 before
    // it is reached.
    int flip = -1;
    // False for a triangle with no area, which the repair leaves out.
    bool usable = false;
};

// A vector in doubles, so the products of large float coordinates keep their precision.
using Wide3 = std::array<double, 3>;

// Returns `point` minus `origin`, in doubles.
Wide3 relative(const float* point, const float* origin) {
    return {
        double(point[0]) - origin[0], double(point[1]) - origin[1], double(point[2]) - origin[2]
    };
}

// Returns the cross product of `a` and `b`.
Wide3 cross(const Wide3& a, const Wide3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// Returns the dot product of `a` and `b`.
double dot(const Wide3& a, const Wide3& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Finds each triangle's shared corners, fills `faces` with them, and records in `edges` which
// triangles use each edge. `indices` must be whole triangles that point inside `vertices`.
void map_faces(
    std::span<const Vertex> vertices,
    std::span<const std::uint32_t> indices,
    std::vector<Face>& faces,
    std::unordered_map<std::uint64_t, Edge>& edges
) {
    std::unordered_map<CornerKey, std::uint32_t, CornerHash> corners;

    // Find each triangle's corners and record which triangles use each edge.
    for (std::size_t face = 0; face < faces.size(); ++face) {
        auto& info = faces[face];
        const auto& a = vertices[indices[face * 3]];
        const auto& b = vertices[indices[face * 3 + 1]];
        const auto& c = vertices[indices[face * 3 + 2]];

        const auto normal =
            cross(relative(b.position, a.position), relative(c.position, a.position));
        const double area = dot(normal, normal);

        // A triangle with no area (or a broken one) has no facing to agree with; leave it out.
        if (!std::isfinite(area) || area <= 0) {
            continue;
        }

        // Map each corner to its shared corner number, adding new ones as they turn up.
        for (unsigned i = 0; i < 3; ++i) {
            const auto key = corner_key(vertices[indices[face * 3 + i]]);

            info.corners[i] =
                corners.try_emplace(key, static_cast<std::uint32_t>(corners.size())).first->second;
        }

        info.usable = true;

        // Record the triangle's use of each of its three edges.
        for (unsigned i = 0; i < 3; ++i) {
            const auto from = info.corners[i];
            const auto to = info.corners[(i + 1) % 3];
            auto& edge = edges[edge_key(from, to)];

            // Only the first two uses are kept; the count still goes up so a third marks the edge
            // non-manifold.
            if (edge.count < edge.uses.size()) {
                edge.uses[edge.count] = {face, from < to};
            }

            ++edge.count;
        }
    }
}

// What growing one component found about its shape.
struct ComponentShape {
    // False when the component cannot be turned to face one way.
    bool orientable = true;
    // False when an edge of the component is a border, so it is an open surface.
    bool closed = true;
};

// Grows `component`, which holds its first triangle, across shared edges, giving each new
// triangle in `faces` the flip that agrees with its neighbour. Returns what the walk found.
ComponentShape grow_component(
    std::vector<Face>& faces,
    const std::unordered_map<std::uint64_t, Edge>& edges,
    std::vector<std::size_t>& component
) {
    ComponentShape shape;

    // Grow the component across shared edges, giving each new triangle the flip that agrees
    // with its neighbour.
    for (std::size_t at = 0; at < component.size(); ++at) {
        const auto face = component[at];
        const auto& info = faces[face];

        // Look across each of the triangle's three edges.
        for (unsigned i = 0; i < 3; ++i) {
            const auto from = info.corners[i];
            const auto to = info.corners[(i + 1) % 3];
            const auto& edge = edges.at(edge_key(from, to));

            // An edge used once is a border (the shell is open); more than twice cannot be
            // oriented.
            if (edge.count != 2) {
                shape.closed = false;
                shape.orientable &= edge.count == 1;
                continue;
            }

            const auto& other = edge.uses[edge.uses[0].face == face ? 1 : 0];
            const int expected = info.flip ^ int(other.ascending == (from < to));
            auto& neighbour = faces[other.face];

            // A neighbour reached first takes the expected flip; one seen before must agree
            // with it.
            if (neighbour.flip < 0) {
                neighbour.flip = expected;
                component.push_back(other.face);
            } else {
                shape.orientable &= neighbour.flip == expected;
            }
        }
    }

    return shape;
}

// Returns how much the triangle `a`, `b`, `c` says the component faces its current way: its part
// of the signed volume about `origin` when `closed`, else its agreement with the authored normals.
double facing_contribution(
    const Vertex& a, const Vertex& b, const Vertex& c, const float* origin, bool closed
) {
    const auto normal = cross(relative(b.position, a.position), relative(c.position, a.position));

    // A closed shell faces outward when its signed volume is positive; an open one, its
    // authored normals.
    if (closed) {
        return dot(relative(a.position, origin), normal);
    }

    const Wide3 authored{
        double(a.normal[0]) + b.normal[0] + c.normal[0],
        double(a.normal[1]) + b.normal[1] + c.normal[1],
        double(a.normal[2]) + b.normal[2] + c.normal[2]
    };

    return dot(authored, normal);
}

// Which way a component faces, and how sure that is.
struct FacingScore {
    // Positive when the component faces the right way with each flip applied.
    double score = 0;
    // The sum of the sizes of every contribution.
    double evidence = 0;
};

// Scores which way the triangles of `component` face, once each has its flip applied. The signed
// volume is taken about the first corner of the component's first triangle.
FacingScore score_component(
    std::span<const Vertex> vertices,
    std::span<const std::uint32_t> indices,
    const std::vector<Face>& faces,
    const std::vector<std::size_t>& component,
    bool closed
) {
    const auto* origin = vertices[indices[component.front() * 3]].position;
    FacingScore facing;

    // Score which way the component faces, once each triangle has its flip applied.
    for (const auto face : component) {
        const auto& a = vertices[indices[face * 3]];
        const auto& b = vertices[indices[face * 3 + 1]];
        const auto& c = vertices[indices[face * 3 + 2]];
        const double contribution = facing_contribution(a, b, c, origin, closed);

        // A triangle whose contribution overflowed gives no evidence.
        if (std::isfinite(contribution)) {
            facing.evidence += std::abs(contribution);
            facing.score += faces[face].flip ? -contribution : contribution;
        }
    }

    return facing;
}
}  // namespace

std::size_t repair_mesh_winding(
    std::span<const Vertex> vertices, std::span<std::uint32_t> indices
) {
    // Indices that are not whole triangles, or point past the vertices, are left untouched.
    if (indices.size() % 3 != 0 || std::ranges::any_of(indices, [&](std::uint32_t index) {
            return index >= vertices.size();
        })) {
        return 0;
    }

    std::unordered_map<std::uint64_t, Edge> edges;
    std::vector<Face> faces(indices.size() / 3);

    map_faces(vertices, indices, faces, edges);

    std::size_t repaired = 0;
    std::vector<std::size_t> component;

    // Walk each connected component once, from its first usable triangle.
    for (std::size_t start = 0; start < faces.size(); ++start) {
        // Triangles left out or already reached by an earlier component are skipped.
        if (!faces[start].usable || faces[start].flip >= 0) {
            continue;
        }

        component.clear();
        component.push_back(start);
        faces[start].flip = 0;
        const auto shape = grow_component(faces, edges, component);

        // A component that cannot be oriented one way (a Moebius strip, a non-manifold edge) is
        // left as is.
        if (!shape.orientable) {
            continue;
        }

        const auto facing = score_component(vertices, indices, faces, component, shape.closed);

        // Zero signed volume has no inside. On an open surface require strong normal agreement.
        if (std::abs(facing.score) <= facing.evidence * (shape.closed ? 1e-9 : .5)) {
            continue;
        }

        // Flip the triangles whose final facing disagrees with the score's sign.
        for (const auto face : component) {
            // A triangle is flipped by swapping its last two indices.
            if (bool(faces[face].flip) != (facing.score < 0)) {
                std::swap(indices[face * 3 + 1], indices[face * 3 + 2]);
                ++repaired;
            }
        }
    }

    return repaired;
}
}  // namespace openrac::scene
