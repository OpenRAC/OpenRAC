// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "scene/mesh_winding.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "scene/level.h"

namespace openrac::scene {
namespace {
using CornerKey = std::array<std::uint32_t, 8>;

std::uint32_t float_key(float value) {
    return value == 0.f ? 0u : std::bit_cast<std::uint32_t>(value);
}

CornerKey corner_key(const Vertex& vertex) {
    // Cross UV and material seams, but keep coincident vertices that animate differently apart.
    CornerKey key{};

    for (unsigned i = 0; i < 3; ++i) {
        key[i] = float_key(vertex.position[i]);
    }

    for (unsigned i = 0; i < 4; ++i) {
        if (vertex.weights[i] != 0.f) {
            key[3] |= std::uint32_t(vertex.joints[i]) << (i * 8);
            key[4 + i] = float_key(vertex.weights[i]);
        }
    }

    return key;
}

struct CornerHash {
    std::size_t operator()(const CornerKey& key) const noexcept {
        std::size_t hash = 0;

        for (const auto word : key) {
            hash ^= word + std::size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
        }

        return hash;
    }
};

struct EdgeUse {
    std::size_t face = 0;
    bool ascending = false;
};

struct Edge {
    std::array<EdgeUse, 2> uses{};
    unsigned count = 0;
};

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    return (std::uint64_t{std::min(a, b)} << 32) | std::max(a, b);
}

struct Face {
    std::array<std::uint32_t, 3> corners{};
    int flip = -1;
    bool usable = false;
};

using Wide3 = std::array<double, 3>;

Wide3 relative(const float* point, const float* origin) {
    return {
        double(point[0]) - origin[0], double(point[1]) - origin[1], double(point[2]) - origin[2]
    };
}

Wide3 cross(const Wide3& a, const Wide3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

double dot(const Wide3& a, const Wide3& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
}  // namespace

std::size_t repair_mesh_winding(
    std::span<const Vertex> vertices, std::span<std::uint32_t> indices
) {
    if (indices.size() % 3 != 0 || std::ranges::any_of(indices, [&](std::uint32_t index) {
            return index >= vertices.size();
        })) {
        return 0;
    }

    std::unordered_map<CornerKey, std::uint32_t, CornerHash> corners;
    std::unordered_map<std::uint64_t, Edge> edges;
    std::vector<Face> faces(indices.size() / 3);

    for (std::size_t face = 0; face < faces.size(); ++face) {
        auto& info = faces[face];
        const auto& a = vertices[indices[face * 3]];
        const auto& b = vertices[indices[face * 3 + 1]];
        const auto& c = vertices[indices[face * 3 + 2]];

        const auto normal =
            cross(relative(b.position, a.position), relative(c.position, a.position));
        const double area = dot(normal, normal);

        if (!std::isfinite(area) || area <= 0) {
            continue;
        }

        for (unsigned i = 0; i < 3; ++i) {
            const auto key = corner_key(vertices[indices[face * 3 + i]]);

            info.corners[i] =
                corners.try_emplace(key, static_cast<std::uint32_t>(corners.size())).first->second;
        }

        info.usable = true;

        for (unsigned i = 0; i < 3; ++i) {
            const auto from = info.corners[i], to = info.corners[(i + 1) % 3];
            auto& edge = edges[edge_key(from, to)];

            if (edge.count < edge.uses.size()) {
                edge.uses[edge.count] = {face, from < to};
            }

            ++edge.count;
        }
    }

    std::size_t repaired = 0;
    std::vector<std::size_t> component;

    for (std::size_t start = 0; start < faces.size(); ++start) {
        if (!faces[start].usable || faces[start].flip >= 0) {
            continue;
        }

        component.clear();
        component.push_back(start);
        faces[start].flip = 0;
        bool orientable = true;
        bool closed = true;

        for (std::size_t at = 0; at < component.size(); ++at) {
            const auto face = component[at];
            const auto& info = faces[face];

            for (unsigned i = 0; i < 3; ++i) {
                const auto from = info.corners[i], to = info.corners[(i + 1) % 3];
                const auto& edge = edges.at(edge_key(from, to));

                if (edge.count != 2) {
                    closed = false;
                    orientable &= edge.count == 1;
                    continue;
                }

                const auto& other = edge.uses[edge.uses[0].face == face ? 1 : 0];
                const int expected = info.flip ^ int(other.ascending == (from < to));
                auto& neighbour = faces[other.face];

                if (neighbour.flip < 0) {
                    neighbour.flip = expected;
                    component.push_back(other.face);
                } else {
                    orientable &= neighbour.flip == expected;
                }
            }
        }

        if (!orientable) {
            continue;
        }

        const auto* origin = vertices[indices[start * 3]].position;
        double score = 0, evidence = 0;

        for (const auto face : component) {
            const auto& a = vertices[indices[face * 3]];
            const auto& b = vertices[indices[face * 3 + 1]];
            const auto& c = vertices[indices[face * 3 + 2]];

            const auto normal =
                cross(relative(b.position, a.position), relative(c.position, a.position));
            double contribution;

            if (closed) {
                contribution = dot(relative(a.position, origin), normal);
            } else {
                const Wide3 authored{
                    double(a.normal[0]) + b.normal[0] + c.normal[0],
                    double(a.normal[1]) + b.normal[1] + c.normal[1],
                    double(a.normal[2]) + b.normal[2] + c.normal[2]
                };
                contribution = dot(authored, normal);
            }

            if (std::isfinite(contribution)) {
                evidence += std::abs(contribution);
                score += faces[face].flip ? -contribution : contribution;
            }
        }

        // Zero signed volume has no inside. On an open surface require strong normal agreement.
        if (std::abs(score) <= evidence * (closed ? 1e-9 : .5)) {
            continue;
        }

        for (const auto face : component) {
            if (bool(faces[face].flip) != (score < 0)) {
                std::swap(indices[face * 3 + 1], indices[face * 3 + 2]);
                ++repaired;
            }
        }
    }

    return repaired;
}
}  // namespace openrac::scene
