// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Floor-relative reflection captures centred in connected playable spaces.

#include "enhanced/lighting/environment_placement.h"

#include <algorithm>
#include <limits>
#include <optional>

#include "common/log.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_placement_internal.h"

namespace openrac::lighting::bake_detail {

bool environment_segment_clear(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings
) {
    const auto d = add(b, mul(a, -1));
    const float distance = std::sqrt(dot(d, d));

    return distance < .01f
           || !scene.occluded(
               a,
               mul(d, 1 / distance),
               settings.ray_bias,
               std::max(settings.ray_bias, distance - .05f)
           );
}

// NOLINTNEXTLINE(readability-function-size): six inputs, an API merging, relocation and tests call
bool environment_capture_context_clear(
    const Scene& scene,
    const EnvironmentFloor& a,
    Float3 capture_a,
    const EnvironmentFloor& b,
    Float3 capture_b,
    const BakeSettings& settings
) {
    // Nearby replacement has a stricter same-level requirement than sharing a
    // photograph between independently fitted regions along a ramp.
    return std::abs(a.position[2] - b.position[2]) <= 2
           && environment_capture_visible(scene, a, capture_a, b, capture_b, settings);
}

// NOLINTNEXTLINE(readability-function-size): six inputs, an API capture planning calls
bool environment_capture_visible(
    const Scene& scene,
    const EnvironmentFloor& a,
    Float3 capture_a,
    const EnvironmentFloor& b,
    Float3 capture_b,
    const BakeSettings& settings
) {
    // Both floors must be on the same side of the same water.
    if (a.underwater != b.underwater
        || (a.underwater && a.water_height && b.water_height
            && std::abs(*a.water_height - *b.water_height) > .25f)) {
        return false;
    }

    // The line between the captures must be clear.
    if (!environment_segment_clear(scene, capture_a, capture_b, settings)) {
        return false;
    }

    // And at both receiver heights.
    for (const float height : {1.25f, 2.5f}) {
        capture_a[2] = a.position[2] + height;
        capture_b[2] = b.position[2] + height;

        // A blocked line fails.
        if (!environment_segment_clear(scene, capture_a, capture_b, settings)) {
            return false;
        }
    }

    return true;
}

// Placement, pruning and validation must agree on which lighting spaces can share a capture.
bool environment_spaces_compatible(
    const EnvironmentFloor& source, const EnvironmentFloor& receiver
) {
    // Spaces with known components must share a mood.
    if (source.component != ~0u && receiver.component != ~0u) {
        const bool same_mood =
            source.lighting_labels && receiver.lighting_labels
            && (source.lighting_labels->empty() || receiver.lighting_labels->empty()
                || *source.lighting_labels == *receiver.lighting_labels);
        return source.underwater == receiver.underwater
               && (source.component == receiver.component || same_mood);
    }

    return source.underwater == receiver.underwater
           && (source.room == receiver.room
               || (source.lighting_labels && receiver.lighting_labels
                   && similar_environment_light(source.light, receiver.light)));
}

bool environment_receiver_supported(
    const EnvironmentProbe& probe,
    const EnvironmentFloor& source,
    const EnvironmentFloor& receiver,
    Float3 position
) {
    // Geometry and doorway checks establish room membership; props must not split its influence.
    return environment_spaces_compatible(source, receiver)
           && environment_probe_coverage(probe, position) >= kEnvironmentUsefulCoverage;
}

namespace {
// A cut must retain the source landing's whole player-height envelope, not only its capture centre.
void clip_receiver(
    EnvironmentProbe& probe, const EnvironmentFloor& floor, const EnvironmentFloor& other, Float3 p
) {
    const auto capture = floor.frame.to_local(floor.capture);
    const auto position = floor.frame.to_local(floor.position);
    const auto other_position = floor.frame.to_local(other.position);

    p = floor.frame.to_local(p);
    std::array<unsigned, 3> axes{0, 1, 2};

    std::stable_sort(axes.begin(), axes.end(), [&](unsigned a, unsigned b) {
        return std::abs(other_position[a] - position[a])
               > std::abs(other_position[b] - position[b]);
    });

    // Clip on each axis.
    for (const unsigned axis : axes) {
        const float separation = p[axis] - capture[axis];

        // Points level with the capture are skipped.
        if (std::abs(separation) < .001f) {
            continue;
        }

        const float plane =
            p[axis] - std::copysign(std::min(.25f, std::abs(separation) * .5f), separation);
        bool keeps_landing = true;

        // Each receiver height.
        for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
            const auto receiver = floor.frame.to_local(environment_receiver_position(floor, h));

            keeps_landing = keeps_landing
                            && (separation > 0 ? receiver[axis] + .25f <= plane
                                               : receiver[axis] - .25f >= plane);
        }

        // Only planes that keep the landing and lie past the capture.
        if (!keeps_landing || (separation > 0 ? capture[axis] >= plane : capture[axis] <= plane)) {
            continue;
        }

        // Move the face on the receiver's side to the plane.
        if (separation > 0) {
            probe.maximum[axis] = std::min(probe.maximum[axis], plane);
        } else {
            probe.minimum[axis] = std::max(probe.minimum[axis], plane);
        }

        return;
    }
}

// Apply waterline separation before looking for room-boundary planes; enclosed rooms below pools stay air.
void clip_foreign_spaces(
    EnvironmentProbe& probe, const EnvironmentFloor& floor, std::span<const EnvironmentFloor> floors
) {
    // Clip each floor of another space.
    for (const auto& other : floors) {
        // Compatible floors are skipped.
        if (environment_spaces_compatible(floor, other)) {
            continue;
        }

        const float water = other.water_height.value_or(0.f);

        // An upright dry floor above water stops the box right under the surface.
        if (floor.frame.pitch == Float2{1, 0} && floor.frame.roll == Float2{1, 0}
            && !floor.underwater && other.underwater && other.water_height
            && floor.position[2] >= water - .01f) {
            probe.minimum[2] = std::max(probe.minimum[2], water - .5f);
            continue;
        }

        // Each receiver height.
        for (unsigned height = 0; height < kEnvironmentReceiverHeights.size(); ++height) {
            const auto p = environment_receiver_position(other, height);

            // Clip receivers the probe would cover.
            if (environment_probe_coverage(probe, p) >= kEnvironmentUsefulCoverage) {
                clip_receiver(probe, floor, other, p);
            }
        }
    }
}

// The room's floors above and below the capture height, in a capture's frame.
struct RoomBounds {
    Float3 lo;  // Lowest corner.
    Float3 hi;  // Highest corner.
};

// Gathers `room`'s floors above and below the capture height, in `floor`'s frame, with `floor`.
RoomBounds room_bounds(
    const EnvironmentFloor& floor,
    std::span<const unsigned> room,
    std::span<const EnvironmentFloor> floors
) {
    const auto position = floor.frame.to_local(floor.position);
    Float3 lo = position;
    Float3 hi = lo;

    // Gather the room's floors above and below the capture height.
    for (auto id : room) {
        // Both heights.
        for (const float height : {-.8f, kEnvironmentCaptureHeight + .8f}) {
            auto p = floors[id].position;

            p[2] += height;
            const auto point = floor.frame.to_local(p);

            // Grow the bounds per axis.
            for (unsigned a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], point[a]);
                hi[a] = std::max(hi[a], point[a]);
            }
        }
    }

    return {lo, hi};
}

// Influence covers sloping floors independently of the local parallax geometry proxy: sets the
// influence of `probe` to the room bounds padded by each floor sample's footprint and a full blend
// border, not just its centre point, within the box distance of `options`.
void pad_influence(
    EnvironmentProbe& probe,
    const RoomBounds& bounds,
    std::span<const unsigned> room,
    std::span<const EnvironmentFloor> floors,
    const EnvironmentBakeSettings& options
) {
    const auto& [lo, hi] = bounds;
    const auto capture = probe.frame.to_local(probe.position);

    float footprint_padding = .8f;

    // Pad by the largest floor's footprint.
    for (auto id : room) {
        footprint_padding = std::max(footprint_padding, std::sqrt(.5f * floors[id].area) + .75f);
    }

    // Influence covers sloping floors independently of the local parallax geometry proxy.
    for (unsigned a = 0; a < 3; ++a) {
        probe.minimum[a] =
            std::max(lo[a] - (a == 2 ? 0.f : footprint_padding), capture[a] - options.box_distance);
        probe.maximum[a] =
            std::min(hi[a] + (a == 2 ? 0.f : footprint_padding), capture[a] + options.box_distance);
    }
}

// Waterline clipping keeps air and submerged capture influence separate without changing the GPU format.
void clip_to_water(EnvironmentProbe& probe, const EnvironmentFloor& floor) {
    // Only floors with water.
    if (floor.water_height) {
        // Underwater captures stop at the water.
        if (floor.underwater) {
            probe.maximum[2] =
                *floor
                     .water_height;  // Swimming occupies the whole column, not just the basin floor.
            probe.projection_maximum[2] =
                std::min(probe.projection_maximum[2], *floor.water_height);
        } else {
            probe.minimum[2] = std::max(probe.minimum[2], *floor.water_height - .5f);
        }
    }
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): six inputs, an API placement, planning and relocation call
EnvironmentProbe environment_capture_box(
    const Scene& scene,
    const EnvironmentFloor& floor,
    std::span<const unsigned> room,
    std::span<const EnvironmentFloor> floors,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options
) {
    const auto capture = floor.frame.to_local(floor.capture);
    EnvironmentProbe probe{floor.capture, capture, capture};

    probe.frame = floor.frame;
    const auto [lo, hi] = room_bounds(floor, room, floors);

    // Cast outward on each axis.
    for (unsigned a = 0; a < 3; ++a) {
        // Both directions.
        for (const float sign : {-1.f, 1.f}) {
            Float3 direction{};

            direction[a] = sign;
            const auto hit = scene.trace(
                floor.capture,
                floor.frame.to_world(direction),
                settings.ray_bias,
                options.box_distance
            );
            const float distance = hit.ray.tfar;
            const float bound = capture[a] + sign * distance;

            // The bound is the hit, padded and limited.
            if (sign < 0) {
                probe.minimum[a] = std::max(bound, lo[a] - (a == 2 ? .8f : 2.f));
            } else {
                probe.maximum[a] = std::min(bound, hi[a] + (a == 2 ? options.box_distance : 2.f));
            }
        }
    }

    probe.projection_minimum = probe.minimum;
    probe.projection_maximum = probe.maximum;

    pad_influence(probe, {lo, hi}, room, floors, options);
    clip_to_water(probe, floor);

    clip_foreign_spaces(probe, floor, floors);

    return probe;
}

namespace {
bool covers_floor(
    const EnvironmentProbe& probe, const EnvironmentFloor& source, const EnvironmentFloor& floor
) {
    // Every receiver height.
    for (unsigned height = 0; height < kEnvironmentReceiverHeights.size(); ++height) {
        const auto p = environment_receiver_position(floor, height);

        // Each must be supported.
        if (!environment_receiver_supported(probe, source, floor, p)) {
            return false;
        }
    }

    return true;
}

unsigned centre_floor(
    std::span<const unsigned> room,
    std::span<const EnvironmentFloor> floors,
    bool low_capture = false,
    float nominal_spacing = 0
) {
    Float3 centre{};

    // The mean position of the room.
    for (auto id : room) {
        centre = add(centre, mul(floors[id].position, 1.f / float(room.size())));
    }

    unsigned selected = ~0u;
    float best = -std::numeric_limits<float>::infinity();

    // Score each floor.
    for (auto id : room) {
        // Tight passages remain receivers but must not place a capture inside their ceiling.
        if (!floors[id].capture_candidate
            && (!low_capture || floors[id].capture[2] - floors[id].position[2] < .25f)) {
            continue;
        }

        const auto d = add(floors[id].position, mul(centre, -1));
        // Clearance is a safety margin, not a reason to chase an outdoor edge.
        const float reach_gain = std::max(0.f, floors[id].locality_radius - nominal_spacing);
        const float score = std::min(floors[id].clearance, 2.f) + reach_gain - std::sqrt(dot(d, d));

        // Keep the best.
        if (score > best) {
            best = score;
            selected = id;
        }
    }

    return selected;
}

// The captures placed so far and what placing them reads and reports.
struct Placement {
    const Scene& scene;                         // Visible geometry.
    std::span<const EnvironmentFloor> floors;   // Playable floors.
    const BakeSettings& settings;               // Bake controls.
    const EnvironmentBakeSettings& options;     // Capture limits, with the region budget.
    EnvironmentPlacementReport& report;         // Diagnostics.
    EnvironmentNeighbourhoods& neighbourhoods;  // Floor distances.
    std::vector<EnvironmentProbe>& probes;      // The captures.
    std::vector<unsigned>& origins;             // Each capture's floor.

    // Grow a capture's box, in its own frame, over floor id's receivers. The grown box is clipped
    // against foreign spaces again and returned only if it covers the floor and every floor the
    // capture covered before.
    [[nodiscard]] std::optional<EnvironmentProbe> grow_capture(
        unsigned id, const EnvironmentProbe& probe, const EnvironmentFloor& source, unsigned origin
    ) const {
        const auto& floor = floors[id];

        // Only compatible spaces.
        if (!environment_spaces_compatible(source, floor)) {
            return {};
        }

        auto grown = probe;
        const auto capture = grown.frame.to_local(grown.position);

        // Grow the box over each receiver height.
        for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
            const auto p = grown.frame.to_local(environment_receiver_position(floor, h));

            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                // A full blend border (.75) and a little more around each receiver.
                grown.minimum[a] = std::max(
                    std::min(grown.minimum[a], p[a] - .8f), capture[a] - options.box_distance
                );
                grown.maximum[a] = std::min(
                    std::max(grown.maximum[a], p[a] + .8f), capture[a] + options.box_distance
                );
            }
        }

        clip_foreign_spaces(grown, source, floors);

        // The grown box must cover the floor.
        if (!covers_floor(grown, source, floor)) {
            return {};
        }

        // And keep every nearby floor it already covered.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // Losing one fails.
            if (neighbourhoods.contains(origin, f, true) && covers_floor(probe, source, floors[f])
                && !covers_floor(grown, source, floors[f])) {
                return {};
            }
        }

        return grown;
    }

    // Grow the nearest compatible capture within spacing over floor id.
    void extend_nearest_capture(unsigned id) {
        std::vector<std::pair<float, unsigned>> nearest;

        // Find the nearby compatible captures.
        for (unsigned i = 0; i < probes.size(); ++i) {
            // Only those that reach the floor.
            if (environment_spaces_compatible(floors[origins[i]], floors[id])
                && neighbourhoods.contains(origins[i], id)) {
                nearest.emplace_back(neighbourhoods.distance(origins[i], id), i);
            }
        }

        std::sort(nearest.begin(), nearest.end());

        // Try them nearest first.
        for (auto [distance, i] : nearest) {
            // Keep the first that grows.
            if (const auto grown = grow_capture(id, probes[i], floors[origins[i]], origins[i])) {
                probes[i] = *grown;
                return;
            }
        }
    }

    // Drops from `remaining` the floors a compatible nearby capture already covers.
    void drop_covered(std::vector<unsigned>& remaining) const {
        std::erase_if(remaining, [&](unsigned id) {
            // Look for a capture that covers the floor.
            for (unsigned i = 0; i < probes.size(); ++i) {
                const auto& source = floors[origins[i]];

                // Compatible, nearby and covering.
                if (environment_spaces_compatible(source, floors[id])
                    && neighbourhoods.contains(origins[i], id)
                    && covers_floor(probes[i], source, floors[id])) {
                    return true;
                }
            }
            return false;
        });
    }

    // Neighbouring captures can cover only one side of an island. Keep its own capture central
    // when that position also serves the uncovered side: sets `selected` and `central_probe`.
    void choose_central(
        std::span<const unsigned> room,
        const std::vector<unsigned>& remaining,
        unsigned& selected,
        std::optional<EnvironmentProbe>& central_probe
    ) const {
        const auto central = centre_floor(room, floors, false, options.spacing);

        // A centre floor looks at its local floors.
        if (central != ~0u) {
            const auto local = neighbourhoods.local(central, room);

            const auto probe =
                environment_capture_box(scene, floors[central], local, floors, settings, options);

            // Floors left near the centre need a capture there.
            if (std::any_of(remaining.begin(), remaining.end(), [&](unsigned id) {
                    return neighbourhoods.distance(central, id)
                               <= neighbourhoods.placement_radius(central) + .001f
                           && covers_floor(probe, floors[central], floors[id]);
                })) {
                selected = central;
                central_probe = probe;
            }
        }
    }

    // Prefer borrowing coverage under a low roof. If this space has no suitable neighbour, a
    // lower camera with checked clearance must still serve its receivers: sets `selected`, or
    // returns false when the room is done.
    bool borrow_coverage(std::vector<unsigned>& remaining, unsigned& selected) {
        // Each remaining receiver.
        for (auto id : remaining) {
            extend_nearest_capture(id);
        }

        std::erase_if(remaining, [&](unsigned id) {
            // Look for a capture that covers the floor.
            for (unsigned i = 0; i < probes.size(); ++i) {
                // Nearby and covering.
                if (neighbourhoods.contains(origins[i], id)
                    && covers_floor(probes[i], floors[origins[i]], floors[id])) {
                    return true;
                }
            }
            return false;
        });

        // Done when nothing is left.
        if (remaining.empty()) {
            return false;
        }

        selected = centre_floor(remaining, floors, true, options.spacing);

        // No usable floor ends the room.
        if (selected == ~0u) {
            return false;  // Final validation reports genuinely unusable camera space.
        }

        return true;
    }

    // Adds `probe` at floor `selected`, dropping the floors it covers from `remaining`. Returns
    // false at the capture budget.
    bool add_capture(
        unsigned selected, const EnvironmentProbe& probe, std::vector<unsigned>& remaining
    ) {
        // Stop at the capture budget.
        if (probes.size() >= options.maximum_probes) {
            return false;  // The final per-receiver validation reports any actual remaining holes.
        }

        probes.push_back(probe);
        origins.push_back(selected);
        report.owners.push_back(floors[selected].room);
        bool progressed = false;

        std::erase_if(remaining, [&](unsigned id) {
            const bool covered = neighbourhoods.distance(selected, id)
                                     <= neighbourhoods.placement_radius(selected) + .001f
                                 && covers_floor(probe, floors[selected], floors[id]);
            progressed |= covered;
            return covered;
        });

        // Without progress, stop.
        if (!progressed) {
            // Different captures can cover different receiver heights; only final validation
            // decides whether this floor remains uncovered after all spaces have been filled.
            probes.pop_back();
            origins.pop_back();
            report.owners.pop_back();
            std::erase(remaining, selected);
        }

        return true;
    }

    // Add a capture only for floor coverage not already served by an existing capture.
    void cover_room(std::span<const unsigned> room) {
        std::vector<unsigned> remaining(room.begin(), room.end());

        drop_covered(remaining);

        bool first_capture = true;

        // Place captures until every floor is covered.
        while (!remaining.empty()) {
            // Secondary captures serve the remaining edge or low-level receivers,
            // rather than duplicating the main room and making its central capture redundant.
            const bool primary_capture = first_capture;
            auto selected = centre_floor(remaining, floors, false, options.spacing);
            std::optional<EnvironmentProbe> central_probe;

            // The first capture of a room starts near its centre.
            if (first_capture) {
                // Neighbouring captures can cover only one side of an island. Keep its
                // own capture central when that position also serves the uncovered side.
                choose_central(room, remaining, selected, central_probe);

                first_capture = false;
            }

            // Without a choice, look for borrowed coverage.
            if (selected == ~0u && !borrow_coverage(remaining, selected)) {
                return;
            }

            const auto local = neighbourhoods.local(
                selected, primary_capture ? room : std::span<const unsigned>(remaining)
            );
            const auto probe = central_probe
                                   ? *central_probe
                                   : environment_capture_box(
                                         scene, floors[selected], local, floors, settings, options
                                     );

            // Stop at the capture budget.
            if (!add_capture(selected, probe, remaining)) {
                return;
            }
        }
    }

    // Ownership is provisional: trial-remove small captures, reassign their unique
    // receivers, and refit the surviving boxes before deciding a capture is needed.
    bool prune_probes() {
        auto assignments = assign_environment_receivers(floors, probes, origins, neighbourhoods);
        std::vector<unsigned> order;

        order.reserve(probes.size());

        // List each capture.
        for (unsigned i = 0; i < probes.size(); ++i) {
            order.push_back(i);
        }

        std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
            // Captures with fewer receivers come first.
            if (assignments[a].size() != assignments[b].size()) {
                return assignments[a].size() < assignments[b].size();
            }
            return a > b;
        });
        // Stable IDs retain the preferred central captures when support is equal.
        std::vector<unsigned> ids = order;

        std::sort(ids.begin(), ids.end());

        // Try to remove each capture.
        for (auto id : order) {
            const auto found = std::find(ids.begin(), ids.end(), id);
            const unsigned i = unsigned(found - ids.begin());

            // Removal works when the others still cover.
            if (remove_environment_capture(
                    scene,
                    floors,
                    settings,
                    options,
                    i,
                    probes,
                    origins,
                    assignments,
                    neighbourhoods
                )) {
                report.owners.erase(report.owners.begin() + i);
                ids.erase(found);
            }
        }

        return ids.size() != order.size();
    }

    // Returns the best receiver floor of `receivers` to hold a new capture: the one furthest from
    // a compatible origin, or none.
    unsigned repair_seed(const std::vector<unsigned>& receivers) {
        unsigned selected = ~0u;
        float best = -INFINITY;

        // Pick the best receiver of the probe to hold a new capture.
        for (auto receiver : receivers) {
            const unsigned f = receiver / unsigned(kEnvironmentReceiverHeights.size());

            // Existing origins and low ceilings are skipped.
            if (std::find(origins.begin(), origins.end(), f) != origins.end()
                || floors[f].capture[2] - floors[f].position[2] < .25f) {
                continue;
            }

            float nearest = INFINITY;

            // The distance to the nearest compatible origin.
            for (auto origin : origins) {
                // Only compatible ones.
                if (environment_spaces_compatible(floors[origin], floors[f])) {
                    nearest = std::min(nearest, neighbourhoods.distance(origin, f));
                }
            }

            // Unreachable floors are skipped.
            if (!std::isfinite(nearest)) {
                continue;
            }

            const float score = nearest - (floors[f].capture_candidate ? 0 : options.spacing);

            // Keep the best.
            if (score > best) {
                best = score;
                selected = f;
            }
        }

        return selected;
    }

    // A non-convex local receiver patch may not fit one OBB without crossing a wall or reaching
    // too far. Seeds the least-served end of each `failed` capture; returns how many it added.
    unsigned add_repairs(
        const EnvironmentAssignments& assignments, const std::vector<unsigned>& failed
    ) {
        unsigned added = 0;

        // Each failed probe.
        for (auto probe : failed) {
            // Stop at the budget.
            if (probes.size() >= options.maximum_probes) {
                break;
            }

            const unsigned selected = repair_seed(assignments[probe]);

            // No choice, no capture.
            if (selected == ~0u) {
                continue;
            }

            std::vector<unsigned> candidates;

            // Each receiver's floor is a candidate.
            for (auto receiver : assignments[probe]) {
                candidates.push_back(receiver / unsigned(kEnvironmentReceiverHeights.size()));
            }

            std::sort(candidates.begin(), candidates.end());
            candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
            const auto local = neighbourhoods.local(selected, candidates);

            probes.push_back(
                environment_capture_box(scene, floors[selected], local, floors, settings, options)
            );
            origins.push_back(selected);
            report.owners.push_back(floors[selected].room);
            ++added;
        }

        return added;
    }

    // Adds captures for failed receivers, up to twelve rounds; returns how many it added.
    unsigned repair_captures() {
        unsigned generated = 0;

        // At most twelve rounds.
        for (unsigned iteration = 0; iteration < 12; ++iteration) {
            const auto assignments =
                assign_environment_receivers(floors, probes, origins, neighbourhoods);
            const auto failed = fit_environment_capture_boxes(
                scene, floors, settings, options, probes, origins, &assignments, &neighbourhoods
            );

            // Done when nothing failed.
            if (failed.empty()) {
                break;
            }

            const unsigned added = add_repairs(assignments, failed);

            // Stop when nothing was added.
            if (added == 0) {
                break;
            }

            generated += added;
        }

        return generated;
    }

    // Resets each receiver of the report and records its captures and the capture positions.
    void record_receivers(const EnvironmentAssignments& final_assignments) {
        report.receivers.assign(floors.size() * kEnvironmentReceiverHeights.size(), {});

        // Reset each receiver.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // Each height.
            for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
                auto& receiver =
                    report.receivers[f * unsigned(kEnvironmentReceiverHeights.size()) + h];

                receiver.position = environment_receiver_position(floors[f], h);
                receiver.height = h;
                receiver.water_surface = floors[f].swimming_surface && !floors[f].underwater;
            }
        }

        // Record each capture's receivers.
        for (unsigned i = 0; i < final_assignments.size(); ++i) {
            // Each receiver.
            for (auto receiver : final_assignments[i]) {
                report.receivers[receiver].probes.push_back(i);
            }
        }

        // Record each capture's position.
        for (unsigned i = 0; i < probes.size(); ++i) {
            report.capture_positions.push_back(probes[i].position);

            // And whether it is underwater.
            if (floors[origins[i]].underwater) {
                report.submerged_captures.push_back(i);
            }
        }
    }

    // Records a capture `i` that reaches the non-local receiver `p` of floor `f`.
    void add_placement_conflict(unsigned i, unsigned f, Float3 p, bool compatible) {
        report.placement_conflicts.push_back(
            {p,
             floors[origins[i]].position,
             i,
             origins[i],
             f,
             neighbourhoods.distance(origins[i], f),
             neighbourhoods.radius(origins[i]) + neighbourhoods.overlap(origins[i]),
             !compatible}
        );
    }

    // Checks the receiver of floor `f` at height `h` against each capture.
    void check_receiver(const EnvironmentAssignments& final_assignments, unsigned f, unsigned h) {
        const auto& floor = floors[f];

        const auto p = environment_receiver_position(floor, h);
        float coverage = 0;
        EnvironmentCoverageReceiver receiver{p, h, {}};

        // Against each capture.
        for (unsigned i = 0; i < probes.size(); ++i) {
            const float weight = environment_probe_coverage(probes[i], p);

            // Captures that barely reach are skipped.
            if (weight < kEnvironmentUsefulCoverage) {
                continue;
            }

            const bool compatible = environment_spaces_compatible(floors[origins[i]], floor);

            const bool local_receiver = compatible && neighbourhoods.contains(origins[i], f, true);

            // A capture over a non-local receiver is a conflict.
            if (!local_receiver) {
                add_placement_conflict(i, f, p, compatible);
            }

            // Incompatible spaces are a conflict.
            if (!compatible) {
                ++report.ownership_conflicts;
            } else if (!local_receiver) {
                ++report.locality_conflicts;
            } else if (std::binary_search(
                           final_assignments[i].begin(),
                           final_assignments[i].end(),
                           f * unsigned(kEnvironmentReceiverHeights.size()) + h
                       )
                       && environment_receiver_supported(probes[i], floors[origins[i]], floor, p)) {
                coverage = std::max(coverage, weight);

                // Without full coverage the capture is recorded.
                if (!options.require_full_coverage) {
                    receiver.probes.push_back(i);
                }
            }
        }

        // Without full coverage the receiver is recorded.
        if (!options.require_full_coverage) {
            report.receivers.push_back(std::move(receiver));
        }

        report.minimum_coverage = std::min(report.minimum_coverage, coverage);

        // Uncovered receivers are recorded.
        if (coverage < kEnvironmentUsefulCoverage) {
            report.uncovered.push_back(p);
            report.uncovered_owners.push_back(floor.room);
        }
    }

    // Checks each floor's receivers against the captures.
    void check_receivers(const EnvironmentAssignments& final_assignments) {
        // Check each floor.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // At each height.
            for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
                check_receiver(final_assignments, f, h);
            }
        }
    }

    // Covers each space, prunes, repairs the failed receivers and prunes again.
    void place(const std::vector<std::vector<unsigned>>& spaces) {
        // Cover each space.
        for (const auto& room : spaces) {
            // Empty spaces are skipped.
            if (room.empty()) {
                continue;
            }

            cover_room(room);
        }

        unsigned generated = unsigned(probes.size());

        log::info(
            "reflection placement: {} coverage candidates over {} floors; pruning",
            probes.size(),
            floors.size()
        );

        // Prune while removals work.
        while (prune_probes()) {
            // A successful refit can make an earlier failed removal feasible.
        }

        generated += repair_captures();

        // Repair seeds must participate in fitting before pruning. Removing a seed
        // while its initial box is still provisional can repeatedly undo the repair.
        while (prune_probes()) {
        }

        report.unpruned_probes = generated;
        report.pruned_probes = generated - unsigned(probes.size());
    }

    // Records and checks each receiver's captures.
    void validate() {
        const auto final_assignments =
            assign_environment_receivers(floors, probes, origins, neighbourhoods);
        record_receivers(final_assignments);

        report.validation_samples =
            report.playable_floors * static_cast<unsigned>(kEnvironmentReceiverHeights.size());
        report.capture_bounds = probes;
        check_receivers(final_assignments);
    }

    // Influence regions pick the photographs, within the budget of `photo_options`
    // (the caller's own, not the region budget in `options`).
    void select_photographs(
        const Scene& collision,
        const EnvironmentBakeSettings& photo_options,
        std::vector<EnvironmentInfluence>& influences
    ) {
        log::info("reflection placement: {} valid regions; selecting photographs", probes.size());
        probes = select_environment_captures(
            collision,
            settings,
            photo_options,
            floors,
            probes,
            origins,
            neighbourhoods,
            report,
            influences
        );

        // The budget must hold after planning.
        if (probes.size() > photo_options.maximum_probes) {
            throw std::runtime_error("reflection capture budget exceeded after region planning");
        }
    }
};

// Throws when the placement has a conflict, or a hole under full coverage.
void check_placement(
    const EnvironmentPlacementReport& report,
    const std::vector<EnvironmentProbe>& result,
    const EnvironmentBakeSettings& options,
    unsigned maximum_probes
) {
    // Any conflict, or a hole under full coverage, is an error.
    if (report.ownership_conflicts != 0 || report.locality_conflicts != 0
        || !report.spacing_conflicts.empty()
        || (options.require_full_coverage && (result.empty() || !report.uncovered.empty()))) {
        throw std::runtime_error(
            "environment placement incomplete: " + std::to_string(report.uncovered.size())
            + " uncovered samples, " + std::to_string(report.ownership_conflicts)
            + " ownership conflicts, " + std::to_string(report.spacing_conflicts.size())
            + " spacing conflicts, " + std::to_string(report.locality_conflicts)
            + " nonlocal receivers; " + std::to_string(result.size()) + " captures, safety limit "
            + std::to_string(maximum_probes)
        );
    }
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): eight inputs, a public API the baker and tests call
std::vector<EnvironmentProbe> place_environment_probes(
    const Scene& scene,
    std::span<const ProbeVolume> volumes,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    EnvironmentPlacementReport* output,
    const Scene* gameplay_collision,
    std::vector<EnvironmentInfluence>* influences
) {
    EnvironmentPlacementReport local;
    auto& report = output ? *output : local;

    report = {};

    // Without floors there are no captures.
    if (floors.empty()) {
        // Unless full coverage is needed.
        if (!options.require_full_coverage) {
            return {};
        }

        throw std::runtime_error(
            "environment placement requires gameplay-anchored floor inference"
        );
    }

    auto plan = environment_floor_map(
        scene, volumes, floors, settings, options, report, gameplay_collision
    );
    auto region_options = options;

    // Coverage complexity and photograph storage are independent budgets.
    if (influences) {
        region_options.maximum_probes = kEnvironmentProbeLimit;
    }

    auto& playable = plan.floors;
    auto& spaces = plan.rooms;
    std::vector<EnvironmentProbe> result;
    std::vector<unsigned> origins;

    EnvironmentNeighbourhoods neighbourhoods(
        playable, options.spacing, gameplay_collision ? gameplay_collision : &scene, &settings
    );

    Placement placement{
        scene, playable, settings, region_options, report, neighbourhoods, result, origins
    };

    placement.place(spaces);
    placement.validate();

    check_placement(report, result, options, region_options.maximum_probes);

    // Influence regions pick the photographs.
    if (influences) {
        placement.select_photographs(
            gameplay_collision ? *gameplay_collision : scene, options, *influences
        );
    }

    report.coverage_hash = environment_capture_hash(result);

    return result;
}
}  // namespace openrac::lighting::bake_detail
