// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The environment neighbourhoods (environment_neighbourhood.h): floor distances between captures
// and receivers, and the assignment of receivers to captures.

#include "enhanced/lighting/environment_neighbourhood.h"

#include <algorithm>
#include <cmath>
#include <queue>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_placement_internal.h"

namespace openrac::lighting::bake_detail {
namespace {
// One origin's floor-distance search.
struct DistanceSearch {
    using Node = std::pair<float, unsigned>;

    std::span<const EnvironmentFloor> floors;  // The floors.
    unsigned origin = 0;                       // Where the search starts.
    float reach = 0;                           // Furthest distance kept.
    std::vector<float>& distances;             // Distance to each floor.
    std::vector<bool>& visible;                // Floors in clear view of the origin.
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> queue;  // Floors to spread.

    // Connected, clear space should not pay a Manhattan-grid distance tax. Feet and torso checks
    // prevent shortcuts through walls or low banks: seeds the floors in clear view.
    void seed_visible(const Scene& scene, const BakeSettings& settings) {
        // Each floor.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // The origin and incompatible floors are skipped.
            if (f == origin || !environment_spaces_compatible(floors[origin], floors[f])) {
                continue;
            }

            const auto delta = add(floors[f].position, mul(floors[origin].position, -1));
            const float length = std::sqrt(dot(delta, delta));

            // Floors out of reach are skipped.
            if (length > reach) {
                continue;
            }

            bool clear = true;

            // Check at two heights.
            for (const float height : {.15f, 1.25f}) {
                auto a = floors[origin].position;
                auto b = floors[f].position;

                a[2] += height;
                b[2] += height;

                // A blocked line fails.
                if (!environment_segment_clear(scene, a, b, settings)) {
                    clear = false;
                    break;
                }
            }

            // Visible floors start at their distance.
            if (clear) {
                distances[f] = length;
                visible[f] = true;
                queue.emplace(length, f);
            }
        }
    }

    // Spreads through the floor graph.
    void spread() {
        // Until the queue is empty.
        while (!queue.empty()) {
            const auto [distance, current] = queue.top();
            queue.pop();

            // Stale entries are skipped.
            if (distance > distances[current]) {
                continue;
            }

            // Each neighbour.
            for (auto next : floors[current].neighbours) {
                // Incompatible floors are skipped.
                if (!environment_spaces_compatible(floors[origin], floors[next])) {
                    continue;
                }

                const auto delta = add(floors[next].position, mul(floors[current].position, -1));
                const float trial = distance + std::sqrt(dot(delta, delta));

                // Keep a shorter distance within reach.
                if (trial <= reach && trial < distances[next]) {
                    distances[next] = trial;
                    queue.emplace(trial, next);
                }
            }
        }
    }
};
}  // namespace

EnvironmentNeighbourhoods::EnvironmentNeighbourhoods(
    std::span<const EnvironmentFloor> floors,
    float radius,
    const Scene* scene,
    const BakeSettings* settings
)
    : m_floors(floors),
      m_radius(radius),
      m_overlap(std::min(4.f, radius * .15f)),
      m_scene(scene),
      m_settings(settings) {}

float EnvironmentNeighbourhoods::distance(unsigned origin, unsigned receiver) {
    const auto [entry, fresh] = m_distances.try_emplace(origin);
    auto& distances = entry->second;
    auto& visible = m_visible[origin];
    const float reach = radius(origin) + overlap(origin);

    // A new origin starts its search.
    if (fresh) {
        distances.assign(m_floors.size(), INFINITY);
        visible.assign(m_floors.size(), false);
        visible[origin] = true;
        distances[origin] = 0;

        DistanceSearch search{m_floors, origin, reach, distances, visible, {}};

        search.queue.emplace(0, origin);

        // With a scene, seed the floors in clear view.
        if (m_scene && m_settings) {
            search.seed_visible(*m_scene, *m_settings);
        }

        search.spread();
    }

    // Extra open-space reach requires a direct, feet-and-torso-clear view.
    // Graph paths around corners retain the original locality bound.
    return distances[receiver] > m_radius + m_overlap && !visible[receiver] ? INFINITY
                                                                            : distances[receiver];
}

bool EnvironmentNeighbourhoods::contains(unsigned origin, unsigned receiver, bool blending) {
    return distance(origin, receiver) <= radius(origin) + (blending ? overlap(origin) : 0) + .001f;
}

std::vector<unsigned> EnvironmentNeighbourhoods::local(
    unsigned origin, std::span<const unsigned> candidates
) {
    std::vector<unsigned> result;

    // Keep the candidates within the placement radius.
    for (auto id : candidates) {
        // Only those.
        if (distance(origin, id) <= placement_radius(origin) + .001f) {
            result.push_back(id);
        }
    }

    return result;
}

namespace {
// Assigns receivers to the captures that can serve them.
struct ReceiverAssignment {
    std::span<const EnvironmentFloor> floors;   // Receiver floors.
    std::span<const EnvironmentProbe> probes;   // Captures.
    std::span<const unsigned> origins;          // Each capture's floor.
    EnvironmentNeighbourhoods& neighbourhoods;  // Floor distances.
    EnvironmentAssignments& result;             // Receivers of each capture.

    // Assigns the receiver of floor `f` at height `h`.
    void assign(unsigned f, unsigned h) {
        const auto p = environment_receiver_position(floors[f], h);
        float nearest = INFINITY;
        std::vector<std::pair<float, unsigned>> candidates;

        // Find the captures that can serve it.
        for (unsigned i = 0; i < probes.size(); ++i) {
            // Incompatible, far or weak captures are skipped.
            if (!environment_spaces_compatible(floors[origins[i]], floors[f])
                || !neighbourhoods.contains(origins[i], f, true)
                || environment_probe_coverage(probes[i], p) < kEnvironmentUsefulCoverage) {
                continue;
            }

            const float distance = neighbourhoods.distance(origins[i], f);

            nearest = std::min(nearest, distance);
            candidates.emplace_back(distance, i);
        }

        // Assign it to those near the nearest.
        for (auto [distance, i] : candidates) {
            // Within the blend width.
            if (distance <= nearest + neighbourhoods.blend_width()) {
                result[i].push_back(f * unsigned(kEnvironmentReceiverHeights.size()) + h);
            }
        }
    }
};
}  // namespace

EnvironmentAssignments assign_environment_receivers(
    std::span<const EnvironmentFloor> floors,
    std::span<const EnvironmentProbe> probes,
    std::span<const unsigned> origins,
    EnvironmentNeighbourhoods& neighbourhoods
) {
    EnvironmentAssignments result(probes.size());
    ReceiverAssignment assignment{floors, probes, origins, neighbourhoods, result};

    // Assign each receiver.
    for (unsigned f = 0; f < floors.size(); ++f) {
        // At each height.
        for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
            assignment.assign(f, h);
        }
    }

    return result;
}
}  // namespace openrac::lighting::bake_detail
