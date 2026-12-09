// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Floor distances between reflection captures and their receivers, with collision-checked shortcuts
// through open space, and the receiver assignment built on them.

#pragma once
#include <algorithm>
#include <map>

#include "enhanced/lighting/environment_floor_map.h"

namespace openrac::lighting::bake_detail {
// Bounded floor distances with collision-checked visibility shortcuts. This
// lighting-only graph never adds gameplay traversal edges.
class EnvironmentNeighbourhoods {
public:
    // Prepares searches over `floors` out to `radius`; `scene` and `settings`, when given, add
    // line-of-sight shortcuts. All three must outlive this object.
    EnvironmentNeighbourhoods(
        std::span<const EnvironmentFloor> floors,
        float radius,
        const Scene* scene = nullptr,
        const BakeSettings* settings = nullptr
    );
    // Returns the distance from `origin` to `receiver` through the floor graph; infinity past the
    // radius.
    float distance(unsigned origin, unsigned receiver);
    // Returns true when `receiver` is within `origin`'s radius, plus the overlap when `blending`.
    bool contains(unsigned origin, unsigned receiver, bool blending = false);
    // Returns the `candidates` within `origin`'s placement radius.
    std::vector<unsigned> local(unsigned origin, std::span<const unsigned> candidates);

    // Returns the search radius.
    [[nodiscard]] float radius() const { return m_radius; }

    // Returns the radius of `origin`, widened by its own locality.
    [[nodiscard]] float radius(unsigned origin) const {
        return std::max(m_radius, m_floors[origin].locality_radius);
    }

    // Returns the overlap allowed past the radius.
    [[nodiscard]] float overlap() const { return m_overlap; }

    // Returns the overlap allowed past `origin`'s radius.
    [[nodiscard]] float overlap(unsigned origin) const {
        return std::min(4.f, radius(origin) * .15f);
    }

    // Returns the width of the blend at a region's edge.
    [[nodiscard]] float blend_width() const { return std::min(1.5f, m_radius * .1f); }

    // Leave room for the diagonal of a fitted rectangular footprint and its apron.
    [[nodiscard]] float placement_radius(unsigned origin) const {
        return radius(origin) * .70710678f;
    }

private:
    std::span<const EnvironmentFloor> m_floors;  // The floors; owned by the caller.
    // Search radius and overlap.
    float m_radius;
    float m_overlap;
    // Distances found from each origin searched.
    std::map<unsigned, std::vector<float>> m_distances;
    // Shortcut visibility from each origin searched.
    std::map<unsigned, std::vector<bool>> m_visible;
    const Scene* m_scene;            // Scene for shortcuts; null for none.
    const BakeSettings* m_settings;  // Settings for shortcuts; null for none.
};

// The captures that serve each receiver.
using EnvironmentAssignments =
    std::vector<std::vector<unsigned>>;  // Floor index * 3 + receiver height.
// Returns the captures that serve each receiver at floor, body and head height.
EnvironmentAssignments assign_environment_receivers(
    std::span<const EnvironmentFloor> floors,
    std::span<const EnvironmentProbe> probes,
    std::span<const unsigned> origins,
    EnvironmentNeighbourhoods& neighbourhoods
);
}  // namespace openrac::lighting::bake_detail
