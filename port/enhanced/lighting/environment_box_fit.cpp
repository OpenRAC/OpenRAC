// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Constrained fitting of the actual reflection receiver domain, independent of capture placement.

#include <algorithm>
#include <cmath>
#include <map>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_placement_internal.h"
#include "enhanced/lighting/probe_fit.h"

namespace openrac::lighting::bake_detail {
namespace {
struct Receiver {
    Float3 position;
    float margin;
};

// Returns twice the signed area of triangle `a b c`; positive turns left.
double turn(Float2 a, Float2 b, Float2 c) {
    return (double(b[0]) - a[0]) * (double(c[1]) - a[1])
           - (double(b[1]) - a[1]) * (double(c[0]) - a[0]);
}

// Returns the convex hull of sorted, distinct `points`, counter-clockwise.
std::vector<Float2> convex_hull(const std::vector<Float2>& points) {
    std::vector<Float2> hull;

    // The lower chain.
    for (const auto p : points) {
        // Drop turns that are not to the left.
        while (hull.size() >= 2 && turn(hull[hull.size() - 2], hull.back(), p) <= 0) {
            hull.pop_back();
        }

        hull.push_back(p);
    }

    const auto lower = hull.size();

    // The upper chain.
    for (auto it = points.rbegin() + 1; it != points.rend(); ++it) {
        // Drop turns that are not to the left.
        while (hull.size() > lower && turn(hull[hull.size() - 2], hull.back(), *it) <= 0) {
            hull.pop_back();
        }

        hull.push_back(*it);
    }

    hull.pop_back();

    return hull;
}

// True when `p` is strictly inside convex `hull`.
bool inside_hull(const std::vector<Float2>& hull, Float3 p) {
    bool inside = true;

    // Inside every edge.
    for (unsigned i = 0; i < hull.size(); ++i) {
        inside &= turn(hull[i], hull[(i + 1) % hull.size()], {p[0], p[1]}) > 1e-6;
    }

    return inside;
}

// A box is convex. On an exact horizontal receiver plane, a foreign point
// strictly inside the required receivers' hull cannot be excluded by any rotation.
// This is a feasibility proof, not an approximation of the orientation search.
bool convex_conflict(
    std::span<const Receiver> required, std::span<const Float3> foreign, float margin
) {
    std::map<float, std::vector<Float2>> planes;

    // Group the required points by height.
    for (const auto& r : required) {
        // Only points with at least the margin.
        if (r.margin >= margin) {
            planes[r.position[2]].push_back({r.position[0], r.position[1]});
        }
    }

    // Make a hull on each plane.
    for (auto& [z, points] : planes) {
        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());

        // Fewer than three points make no hull.
        if (points.size() < 3) {
            points.clear();
            continue;
        }

        points = convex_hull(points);
    }

    // Check each foreign point.
    for (auto p : foreign) {
        const auto plane = planes.find(p[2]);

        // Planes without a hull are skipped.
        if (plane == planes.end() || plane->second.size() < 3) {
            continue;
        }

        const auto& hull = plane->second;

        // A foreign point inside a hull is a conflict.
        if (inside_hull(hull, p)) {
            return true;
        }
    }

    return false;
}

float boundary_distance(const EnvironmentProbe& p, Float3 position) {
    const auto local = p.frame.to_local(position);
    float distance = .75f;

    // The distance to the nearest face per axis.
    for (unsigned a = 0; a < 3; ++a) {
        distance = std::min({distance, local[a] - p.minimum[a], p.maximum[a] - local[a]});
    }

    return distance;
}

double volume(const EnvironmentProbe& p) {
    return double(p.maximum[0] - p.minimum[0]) * (p.maximum[1] - p.minimum[1])
           * (p.maximum[2] - p.minimum[2]);
}

float useful_distance() {
    float lo = 0;
    float hi = .75f;

    // Bisect 24 times for the useful distance.
    for (unsigned i = 0; i < 24; ++i) {
        const float m = (lo + hi) * .5f;
        const float t = m / .75f;

        // Below the useful coverage, move up.
        if (t * t * (3 - 2 * t) < kEnvironmentUsefulCoverage) {
            lo = m;
        } else {
            hi = m;
        }
    }

    return hi;
}
}  // namespace

namespace {
// The inputs of fit_environment_capture_boxes that every capture shares.
struct BoxFitContext {
    std::span<const EnvironmentFloor> floors;   // Every floor.
    const EnvironmentBakeSettings& options;     // Capture limits.
    std::span<const unsigned> origins;          // Each capture's floor.
    const EnvironmentAssignments* assignments;  // Each capture's receivers, or null.
    EnvironmentNeighbourhoods* neighbourhoods;  // Reachable floors, or null.
    std::span<const float> inherited_margins;   // Earlier blend margins, or empty.
    float useful = 0;                           // Distance of useful coverage.
};

// The receivers one capture's box must hold, every point it is fitted around and their bounds.
struct BoxReceivers {
    std::vector<Receiver> required;  // Receivers and the margins they need.
    std::vector<Float3> points;      // The capture and each required receiver.
    Float3 lo{};                     // Lower bounds of the points.
    Float3 hi{};                     // Upper bounds of the points.

    // Adds `position`, which needs `margin` inside the box.
    void add(Float3 position, float margin) {
        required.push_back({position, margin});
        points.push_back(position);

        // Grow the bounds per axis.
        for (unsigned a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], position[a]);
            hi[a] = std::max(hi[a], position[a]);
        }
    }
};

// Returns which receivers capture `i` must hold: those assigned to it, or every receiver when
// there are no assignments.
std::vector<bool> assigned_receivers(const BoxFitContext& context, unsigned i) {
    const auto& floors = context.floors;
    const auto* assignments = context.assignments;

    std::vector<bool> assigned(floors.size() * kEnvironmentReceiverHeights.size(), !assignments);

    // Mark the assigned receivers.
    if (assignments) {
        // Each receiver.
        for (auto receiver : (*assignments)[i]) {
            assigned[receiver] = true;
        }
    }

    return assigned;
}

// Returns the receivers capture `i`, at `original`, must keep inside its box.
BoxReceivers required_receivers(
    const BoxFitContext& context, unsigned i, const EnvironmentProbe& original
) {
    const auto& floors = context.floors;
    const auto* assignments = context.assignments;
    const auto inherited_margins = context.inherited_margins;
    const auto& source = floors[context.origins[i]];
    const auto assigned = assigned_receivers(context, i);
    BoxReceivers result{{}, {original.position}, original.position, original.position};

    // Gather the required receivers.
    for (unsigned f = 0; f < floors.size(); ++f) {
        const auto& floor = floors[f];

        // Incompatible floors are skipped.
        if (!environment_spaces_compatible(source, floor)) {
            continue;
        }

        // Each height.
        for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
            // Unassigned receivers are skipped.
            if (!assigned[f * unsigned(kEnvironmentReceiverHeights.size()) + h]) {
                continue;
            }

            const auto position = environment_receiver_position(floor, h);

            const bool covered =
                environment_probe_coverage(original, position) >= kEnvironmentUsefulCoverage;

            // Without assignments only covered receivers count.
            if (!assignments && !covered) {
                continue;
            }

            // Preserve existing blend strength, rather than reducing every
            // boundary to the minimum useful weight merely to get a smaller box.
            const unsigned receiver = f * unsigned(kEnvironmentReceiverHeights.size()) + h;
            const float inherited = inherited_margins.empty() ? 0 : inherited_margins[receiver];

            const float boundary = covered ? boundary_distance(original, position) : 0.f;
            const float fallback = covered ? boundary : .75f;
            const float margin = inherited > 0 ? std::max(inherited, boundary) : fallback;

            result.add(position, margin + .0001f);
        }
    }

    return result;
}

// Receivers of other spaces near one capture's box.
struct ForeignReceivers {
    std::vector<Float3> points;   // Those within the box's reach.
    bool original_leaks = false;  // True when the original box covers any of them.
};

// Returns the foreign receivers near the box of capture `i` around `receivers`.
ForeignReceivers foreign_receivers(
    const BoxFitContext& context,
    unsigned i,
    const EnvironmentProbe& original,
    const BoxReceivers& receivers
) {
    const auto& floors = context.floors;
    const auto& origins = context.origins;
    auto* neighbourhoods = context.neighbourhoods;
    const auto& source = floors[origins[i]];
    const auto& lo = receivers.lo;
    const auto& hi = receivers.hi;

    // Any candidate's corners lie inside this conservative support sphere.
    // Discard distant foreign receivers before evaluating angular candidates.
    const auto centre = mul(add(lo, hi), .5f);

    const float radius = std::sqrt(dot(add(hi, mul(lo, -1)), add(hi, mul(lo, -1)))) * .5f + .751f;
    ForeignReceivers result;

    // Gather the foreign receivers near the box.
    for (unsigned f = 0; f < floors.size(); ++f) {
        const auto& floor = floors[f];

        // Compatible, nearby floors are not foreign.
        if (environment_spaces_compatible(source, floor)
            && (!neighbourhoods || neighbourhoods->contains(origins[i], f, true))) {
            continue;
        }

        // Each height.
        for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
            const auto p = environment_receiver_position(floor, h);
            const auto d = add(p, mul(centre, -1));

            result.original_leaks |=
                environment_probe_coverage(original, p) >= kEnvironmentUsefulCoverage;

            // Only those within the box's reach.
            if (dot(d, d) <= 3 * radius * radius) {
                result.points.push_back(p);
            }
        }
    }

    return result;
}

// Returns the volume of the `original` box when it keeps every margin of `required` and covers
// no `foreign` receiver (`leaks` says it covers one already), or infinity.
double starting_volume(
    const EnvironmentProbe& original,
    bool leaks,
    std::span<const Receiver> required,
    std::span<const Float3> foreign
) {
    const bool original_leaks = leaks;

    // The old box need not lie inside the new domain's broad-phase sphere.
    // Validate it against every foreign receiver before retaining it.
    double best_volume = original_leaks ? INFINITY : volume(original);

    // The original box must keep every margin.
    for (const auto& receiver : required) {
        // Otherwise it is not a valid start.
        if (boundary_distance(original, receiver.position) + .0002f < receiver.margin) {
            best_volume = INFINITY;
        }
    }

    // And must not cover a foreign point.
    for (auto p : foreign) {
        // Otherwise it is not a valid start.
        if (environment_probe_coverage(original, p) >= kEnvironmentUsefulCoverage) {
            best_volume = INFINITY;
        }
    }

    return best_volume;
}

// The search for one capture's smallest box: each trial frame's box and the best so far.
struct BoxSearch {
    const EnvironmentProbe& original;        // The capture as placed.
    const EnvironmentFloor& source;          // Its floor.
    std::span<const Receiver> required;      // Receivers the box must hold.
    std::span<const Float3> foreign;         // Receivers it must not cover.
    const EnvironmentBakeSettings& options;  // Capture limits.
    float useful = 0;                        // Distance of useful coverage.
    EnvironmentProbe best;                   // Smallest box so far.
    double best_volume = 0;                  // Its volume.

    // Returns the box in `frame` around the capture and every required receiver.
    [[nodiscard]] EnvironmentProbe grow(ProbeFrame frame, Float3 camera) const {
        auto candidate = original;

        candidate.frame = frame;

        // Start from the camera per axis.
        for (unsigned a = 0; a < 3; ++a) {
            candidate.minimum[a] = camera[a] - .01f;
            candidate.maximum[a] = camera[a] + .01f;
        }

        // Grow over each required receiver.
        for (const auto& receiver : required) {
            const auto p = frame.to_local(receiver.position);

            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                candidate.minimum[a] = std::min(candidate.minimum[a], p[a] - receiver.margin);
                candidate.maximum[a] = std::max(candidate.maximum[a], p[a] + receiver.margin);
            }
        }

        // Swimming receivers describe the whole submerged column. A
        // tighter fit must retain its waterline even when the highest
        // sampled receiver is lower than that boundary.
        if (source.underwater && source.water_height && frame.pitch == Float2{1, 0}
            && frame.roll == Float2{1, 0}) {
            candidate.maximum[2] = std::max(candidate.maximum[2], *source.water_height);
        }

        return candidate;
    }

    // Returns the volume of the box in `frame`, or infinity when it reaches too far or covers a
    // foreign receiver; keeps it when it is the smallest yet.
    double try_frame(ProbeFrame frame) {
        const auto camera = frame.to_local(original.position);
        const auto candidate = grow(frame, camera);

        // Check the distance limit per axis.
        for (unsigned a = 0; a < 3; ++a) {
            // Too far is no box.
            if (camera[a] - candidate.minimum[a] > options.box_distance + .001f
                || candidate.maximum[a] - camera[a] > options.box_distance + .001f) {
                return double(INFINITY);
            }
        }

        // Check each foreign point.
        for (auto p : foreign) {
            // One inside is no box.
            if (boundary_distance(candidate, p) >= useful - .0001f) {
                return double(INFINITY);
            }
        }

        const double cost = volume(candidate);

        // Keep a smaller box.
        if (cost < best_volume - 1e-5) {
            best_volume = cost;
            best = candidate;
        }

        return cost;
    }
};

// Sets the projection box of `best` from rays cast outward along each of its axes.
void trace_projection(
    const Scene& scene,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    EnvironmentProbe& best
) {
    // Projection is geometric and independent of influence. Trace it once
    // after choosing a valid fit, rather than six rays for every trial frame.
    const auto camera = best.frame.to_local(best.position);

    // Cast outward on each axis.
    for (unsigned a = 0; a < 3; ++a) {
        // Both directions.
        for (const float sign : {-1.f, 1.f}) {
            Float3 direction{};

            direction[a] = sign;
            const auto hit = scene.trace(
                best.position,
                best.frame.to_world(direction),
                settings.ray_bias,
                options.box_distance
            );
            const float bound = camera[a] + sign * std::max(.01f, hit.ray.tfar);

            (sign < 0 ? best.projection_minimum[a] : best.projection_maximum[a]) = bound;
        }
    }
}

// The search's outcome for one capture.
struct FittedBox {
    bool fits = false;                        // True when any box fits.
    std::optional<EnvironmentProbe> smaller;  // A box smaller than the original, if found.
};

// Searches the frames for the smallest box over `receivers` that keeps out `foreign`.
FittedBox smallest_box(
    const BoxFitContext& context,
    const EnvironmentProbe& original,
    const EnvironmentFloor& source,
    const BoxReceivers& receivers,
    const ForeignReceivers& foreign
) {
    const auto& options = context.options;
    const float useful = context.useful;
    const auto& required = receivers.required;

    // The old box need not lie inside the new domain's broad-phase sphere.
    // Validate it against every foreign receiver before retaining it.
    BoxSearch search{
        original,
        source,
        required,
        foreign.points,
        options,
        useful,
        original,
        starting_volume(original, foreign.original_leaks, required, foreign.points)
    };
    const auto& best_volume = search.best_volume;

    const bool original_valid = std::isfinite(best_volume);

    search_probe_frame(
        receivers.points,
        [&](ProbeFrame frame) { return search.try_frame(frame); },
        std::span(&original.frame, 1),
        !source.water_height
    );

    // No box, or no smaller one, keeps the original.
    if (!std::isfinite(best_volume) || (original_valid && best_volume >= volume(original) - 1e-5)) {
        return {std::isfinite(best_volume), std::nullopt};
    }

    return {true, search.best};
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): nine inputs, an API placement and tests call
std::vector<unsigned> fit_environment_capture_boxes(
    const Scene& scene,
    std::span<const EnvironmentFloor> floors,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    std::vector<EnvironmentProbe>& probes,
    std::span<const unsigned> origins,
    const EnvironmentAssignments* assignments,
    EnvironmentNeighbourhoods* neighbourhoods,
    std::span<const float> inherited_margins
) {
    const float useful = useful_distance();
    std::vector<unsigned> failed;

    // Fit each capture's box.
    for (unsigned i = 0; i < probes.size(); ++i) {
        const auto original = probes[i];
        const auto& source = floors[origins[i]];

        const BoxFitContext context{
            floors, options, origins, assignments, neighbourhoods, inherited_margins, useful
        };
        const auto receivers = required_receivers(context, i, original);
        const auto& required = receivers.required;

        // Captures with nothing required are skipped.
        if (required.empty()) {
            continue;
        }

        const auto foreign = foreign_receivers(context, i, original, receivers);

        // A foreign point inside the required hull fails.
        if (convex_conflict(required, foreign.points, useful)) {
            failed.push_back(i);
            continue;
        }

        const auto [fits, smaller] = smallest_box(context, original, source, receivers, foreign);

        // No box at all fails.
        if (!fits) {
            failed.push_back(i);
        }

        // Only a smaller box replaces the original.
        if (!smaller) {
            continue;
        }

        auto best = *smaller;

        trace_projection(scene, settings, options, best);
        probes[i] = best;
    }

    return failed;
}

namespace {
// The boxes of the captures that take over a removed capture's receivers.
struct Refit {
    std::vector<EnvironmentProbe> fitted;  // Their boxes.
    std::vector<unsigned> fitted_origins;  // Their floors.
    std::vector<unsigned> indices;         // Their indices.
    EnvironmentAssignments required;       // Their receivers.
};

// Removes one capture, handing the receivers only it covers to others.
class CaptureRemoval {
public:
    // The inputs of remove_environment_capture.
    struct Inputs {
        const Scene& scene;                         // Collision.
        std::span<const EnvironmentFloor> floors;   // Every floor.
        const BakeSettings& settings;               // Bake controls.
        const EnvironmentBakeSettings& options;     // Capture limits.
        unsigned removed = 0;                       // The capture to remove.
        std::vector<EnvironmentProbe>& probes;      // Every capture.
        std::vector<unsigned>& origins;             // Each capture's floor.
        EnvironmentAssignments& assignments;        // Each capture's receivers.
        EnvironmentNeighbourhoods& neighbourhoods;  // Reachable floors.
    };

    // Prepares to remove `in.removed`.
    explicit CaptureRemoval(const Inputs& in) : m_in(in) {}

    // Removes the capture when every receiver stays covered; false leaves everything unchanged.
    bool run() {
        // Every receiver must still be covered.
        if (!find_orphans()) {
            return false;
        }

        const auto nearest = nearest_replacements();

        // An orphan without one fails.
        if (!nearest) {
            return false;
        }

        auto replacements = *nearest;

        // Try the nearest ones first.
        if (attempt(replacements)) {
            return true;
        }

        return try_alternatives(replacements);
    }

private:
    // Returns how many captures other than the removed one cover each receiver.
    [[nodiscard]] std::vector<unsigned> other_capture_counts() const {
        const auto& floors = m_in.floors;
        const auto& assignments = m_in.assignments;
        const auto removed = m_in.removed;

        std::vector<unsigned> counts(floors.size() * kEnvironmentReceiverHeights.size());

        // Count each receiver's other captures.
        for (unsigned i = 0; i < assignments.size(); ++i) {
            // All but the removed one.
            if (i != removed) {
                // Each receiver.
                for (auto receiver : assignments[i]) {
                    ++counts[receiver];
                }
            }
        }

        return counts;
    }

    // Lists the receivers only the removed capture covers, with the margins they had; false when
    // a receiver is left uncovered.
    bool find_orphans() {
        const auto& floors = m_in.floors;
        const auto& probes = m_in.probes;
        const auto removed = m_in.removed;
        auto counts = other_capture_counts();
        auto& orphaned = m_orphaned;
        auto& inherited_margins = m_inherited_margins;
        const auto& assignments = m_in.assignments;

        inherited_margins.resize(counts.size());

        // List the receivers only the removed one covered.
        for (auto receiver : assignments[removed]) {
            // Only those.
            if (!counts[receiver]) {
                orphaned.push_back(receiver);
                const unsigned f = receiver / unsigned(kEnvironmentReceiverHeights.size());
                const unsigned h = receiver % unsigned(kEnvironmentReceiverHeights.size());

                inherited_margins[receiver] =
                    boundary_distance(probes[removed], environment_receiver_position(floors[f], h));
                ++counts[receiver];
            }
        }

        // Every receiver must still be covered.
        if (std::find(counts.begin(), counts.end(), 0u) != counts.end()) {
            return false;
        }

        return true;
    }

    // True when capture `i` may take `receiver`.
    [[nodiscard]] bool eligible(unsigned i, unsigned receiver) const {
        const auto& floors = m_in.floors;
        const auto& origins = m_in.origins;

        const unsigned f = receiver / unsigned(kEnvironmentReceiverHeights.size());

        return i != m_in.removed && environment_spaces_compatible(floors[origins[i]], floors[f])
               && m_in.neighbourhoods.contains(origins[i], f, true);
    }

    // Returns the captures `replacements` would change, with their receivers.
    [[nodiscard]] Refit changed_captures(
        std::span<const unsigned> replacements, EnvironmentAssignments& reassigned
    ) const {
        const auto& probes = m_in.probes;
        const auto& origins = m_in.origins;
        const auto& orphaned = m_orphaned;
        std::vector<bool> affected(probes.size());
        Refit refit;

        auto& [fitted, fitted_origins, indices, required] = refit;

        // Hand each orphan to its replacement.
        for (unsigned r = 0; r < orphaned.size(); ++r) {
            reassigned[replacements[r]].push_back(orphaned[r]);
            affected[replacements[r]] = true;
        }

        // Sort the receivers of each changed capture.
        for (unsigned i = 0; i < probes.size(); ++i) {
            // Only changed ones.
            if (affected[i]) {
                std::sort(reassigned[i].begin(), reassigned[i].end());
                indices.push_back(i);
                fitted.push_back(probes[i]);
                fitted_origins.push_back(origins[i]);
                required.push_back(reassigned[i]);
            }
        }

        return refit;
    }

    // Hands each orphan to its replacement and refits the changed boxes; false leaves everything
    // unchanged.
    bool attempt(std::span<const unsigned> replacements) {
        auto& [scene, floors, settings, options, removed, probes, origins, assignments, neighbourhoods] =
            m_in;
        auto reassigned = assignments;

        auto [fitted, fitted_origins, indices, required] =
            changed_captures(replacements, reassigned);
        const auto& inherited_margins = m_inherited_margins;

        // Refit the changed boxes.
        if (!fit_environment_capture_boxes(
                 scene,
                 floors,
                 settings,
                 options,
                 fitted,
                 fitted_origins,
                 &required,
                 &neighbourhoods,
                 inherited_margins
            )
                 .empty()) {
            return false;
        }

        // Store the refit boxes.
        for (unsigned i = 0; i < indices.size(); ++i) {
            probes[indices[i]] = fitted[i];
        }

        probes.erase(probes.begin() + removed);
        origins.erase(origins.begin() + removed);
        reassigned.erase(reassigned.begin() + removed);
        assignments = std::move(reassigned);

        return true;
    }

    // Returns the nearest eligible capture for each orphan, or nothing when one has none.
    // Returns the nearest capture eligible to take `receiver`, or ~0u when there is none.
    [[nodiscard]] unsigned nearest_capture(unsigned receiver) const {
        const auto& probes = m_in.probes;
        const auto& origins = m_in.origins;
        auto& neighbourhoods = m_in.neighbourhoods;
        const unsigned f = receiver / unsigned(kEnvironmentReceiverHeights.size());
        unsigned replacement = ~0u;
        float nearest = INFINITY;

        // Each capture.
        for (unsigned i = 0; i < probes.size(); ++i) {
            // Only eligible ones.
            if (eligible(i, receiver)) {
                const float distance = neighbourhoods.distance(origins[i], f);

                // Keep the nearest.
                if (distance < nearest) {
                    nearest = distance;
                    replacement = i;
                }
            }
        }

        return replacement;
    }

    // Returns the nearest eligible capture for each orphan, or nothing when one has none.
    [[nodiscard]] std::optional<std::vector<unsigned>> nearest_replacements() const {
        std::vector<unsigned> replacements;

        // Find the nearest eligible capture for each orphan.
        for (auto receiver : m_orphaned) {
            const auto replacement = nearest_capture(receiver);

            // An orphan without one fails.
            if (replacement == ~0u) {
                return std::nullopt;
            }

            replacements.push_back(replacement);
        }

        return replacements;
    }

    // Tries handing every orphan to one larger capture, largest first; false when none can.
    bool try_alternatives(std::vector<unsigned>& replacements) {
        const auto& probes = m_in.probes;
        const auto& assignments = m_in.assignments;
        const auto& orphaned = m_orphaned;

        // Nearest-first can choose a cramped boundary pocket. Also try transferring
        // the complete patch to a larger local domain before retaining another camera.
        std::vector<unsigned> alternatives;

        // List captures that can take every orphan.
        for (unsigned i = 0; i < probes.size(); ++i) {
            // Only those that can.
            if (std::all_of(orphaned.begin(), orphaned.end(), [&](unsigned r) {
                    return eligible(i, r);
                })) {
                alternatives.push_back(i);
            }
        }

        std::stable_sort(alternatives.begin(), alternatives.end(), [&](unsigned a, unsigned b) {
            return assignments[a].size() > assignments[b].size();
        });

        // Try each one alone.
        for (auto i : alternatives) {
            // Skip the one already tried.
            if (std::all_of(replacements.begin(), replacements.end(), [&](unsigned r) {
                    return r == i;
                })) {
                continue;
            }

            std::fill(replacements.begin(), replacements.end(), i);

            // Keep the first that works.
            if (attempt(replacements)) {
                return true;
            }
        }

        return false;
    }

    const Inputs& m_in;                      // The inputs.
    std::vector<unsigned> m_orphaned;        // Receivers only the removed capture covers.
    std::vector<float> m_inherited_margins;  // The margins they had, per receiver.
};
}  // namespace

// NOLINTNEXTLINE(readability-function-size): nine inputs, an API placement and tests call
bool remove_environment_capture(
    const Scene& scene,
    std::span<const EnvironmentFloor> floors,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    unsigned removed,
    std::vector<EnvironmentProbe>& probes,
    std::vector<unsigned>& origins,
    EnvironmentAssignments& assignments,
    EnvironmentNeighbourhoods& neighbourhoods
) {
    return CaptureRemoval({scene,
                           floors,
                           settings,
                           options,
                           removed,
                           probes,
                           origins,
                           assignments,
                           neighbourhoods})
        .run();
}
}  // namespace openrac::lighting::bake_detail
