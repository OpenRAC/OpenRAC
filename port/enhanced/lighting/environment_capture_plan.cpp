// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Select photographs independently of the shape/number of their influence regions.

#include <algorithm>
#include <limits>
#include <map>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_placement_internal.h"

namespace openrac::lighting::bake_detail {
namespace {
// Selects photographs for the coverage regions: a set cover, then photographs added while they
// lower the receivers' error, then each region's cheapest photograph.
struct CaptureSelection {
    const Scene& scene;                              // Collision.
    const BakeSettings& settings;                    // Bake controls.
    const EnvironmentBakeSettings& options;          // Capture limits.
    std::span<const EnvironmentFloor> floors;        // Every floor.
    EnvironmentNeighbourhoods& neighbourhoods;       // Reachable floors.
    EnvironmentPlacementReport& report;              // Diagnostics.
    std::vector<EnvironmentInfluence>& influences;   // Each region's photograph and box.
    std::vector<EnvironmentProbe> regions;           // Coverage regions, then domain patches.
    std::vector<unsigned> origins;                   // Each region's floor.
    unsigned coverage_count = 0;                     // Coverage regions before the patches.
    std::vector<unsigned> region_owners;             // Each region's space.
    unsigned count = 0;                              // Every region.
    std::vector<std::vector<unsigned>> receivers{};  // Floors each region covers.
    std::vector<std::vector<double>> costs{};        // Error of each capture for each region.
    std::vector<bool> chosen{};                      // Captures chosen.
    std::vector<EnvironmentProbe> captures{};        // The chosen photographs.
    std::vector<unsigned> compact{};                 // Each capture's photograph index.
    std::vector<unsigned> owners{};                  // Each photograph's space.

    // Returns the size that normalises floor `f`'s error.
    [[nodiscard]] float scale(unsigned f) const {
        return std::max(
            {floors[f].clearance, floors[f].locality_radius, settings.traversal.player_height}
        );
    }

    // Groups the floors by island and component.
    [[nodiscard]] std::map<std::pair<unsigned, unsigned>, std::vector<unsigned>>
    island_domains() const {
        // Photograph candidates survive independently of coverage pruning. A compact
        // geometric/lighting domain contributes a safe medoid and a local patch;
        // the quality objective decides whether to pay for that photograph.
        std::map<std::pair<unsigned, unsigned>, std::vector<unsigned>> domains;

        // Group the floors by island and component.
        for (unsigned f = 0; f < floors.size(); ++f) {
            const unsigned island = floors[f].island.value_or(floors[f].room);

            // Only floors with an island.
            if (island != ~0u) {
                domains[{island, floors[f].component}].push_back(f);
            }
        }

        return domains;
    }

    // Returns the capture candidate of `domain` nearest its weighted centre, or ~0u.
    [[nodiscard]] unsigned domain_medoid(const std::vector<unsigned>& domain) const {
        Float3 centre{};
        double weight = 0;

        // The weighted centre.
        for (auto f : domain) {
            const double w = floors[f].area / double(scale(f) * scale(f));

            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                centre[a] += float(w * floors[f].position[a]);
            }

            weight += w;
        }

        // Groups without weight have none.
        if (weight <= 0) {
            return ~0u;
        }

        centre = mul(centre, float(1 / weight));
        unsigned selected = ~0u;
        float best = INFINITY;

        // Pick the candidate nearest the centre.
        for (auto f : domain) {
            // Only capture candidates.
            if (!floors[f].capture_candidate) {
                continue;
            }

            const auto d = add(floors[f].position, mul(centre, -1));
            const float error = dot(d, d);

            // Keep the nearest.
            if (error < best) {
                selected = f;
                best = error;
            }
        }

        return selected;
    }

    // Returns the receivers of `local` that `probe`, at floor `selected`, usefully covers.
    [[nodiscard]] EnvironmentAssignments covered_receivers(
        const EnvironmentProbe& probe, unsigned selected, std::span<const unsigned> local
    ) const {
        EnvironmentAssignments required(1);

        // Find the receivers the box covers.
        for (auto f : local) {
            // Incompatible floors are skipped.
            if (!environment_spaces_compatible(floors[selected], floors[f])) {
                continue;
            }

            // Each height.
            for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
                // Covered receivers are required.
                if (environment_probe_coverage(probe, environment_receiver_position(floors[f], h))
                    >= kEnvironmentUsefulCoverage) {
                    required[0].push_back(f * unsigned(kEnvironmentReceiverHeights.size()) + h);
                }
            }
        }

        return required;
    }

    // Returns a box for a photograph at floor `selected` over its nearest floors of `domain`,
    // halving them until one fits; nothing when none does.
    std::optional<EnvironmentProbe> domain_photograph(
        unsigned selected, const std::vector<unsigned>& domain
    ) {
        auto local = neighbourhoods.local(selected, domain);

        std::stable_sort(local.begin(), local.end(), [&](unsigned a, unsigned b) {
            // The selected floor comes first.
            if (a == selected || b == selected) {
                return a == selected && b != selected;
            }
            return neighbourhoods.distance(selected, a) < neighbourhoods.distance(selected, b);
        });
        std::optional<EnvironmentProbe> accepted;

        // A photograph must not disappear just because one box cannot represent
        // its whole domain. Try progressively smaller local neighbourhoods;
        // other regions can still reference the same photograph afterwards.
        while (!local.empty()) {
            auto probe =
                environment_capture_box(scene, floors[selected], local, floors, settings, options);
            const auto required = covered_receivers(probe, selected, local);

            std::vector<EnvironmentProbe> fitted{probe};

            // Fit a box over the required receivers.
            if (!required[0].empty()
                && fit_environment_capture_boxes(
                       scene,
                       floors,
                       settings,
                       options,
                       fitted,
                       std::span(&selected, 1),
                       &required,
                       &neighbourhoods
                )
                       .empty()) {
                accepted = fitted.front();
                break;
            }

            // One floor left, stop.
            if (local.size() == 1) {
                break;
            }

            local.resize((local.size() + 1) / 2);
        }

        return accepted;
    }

    // Adds a photograph region for each geometric and lighting domain, up to the probe limit.
    void add_domain_regions() {
        // Make a region for each group.
        for (const auto& [key, domain] : island_domains()) {
            // Stop at the probe limit.
            if (regions.size() >= kEnvironmentProbeLimit) {
                break;
            }

            const auto selected = domain_medoid(domain);

            // A group without a new origin is skipped.
            if (selected == ~0u
                || std::find(origins.begin(), origins.end(), selected) != origins.end()) {
                continue;
            }

            const auto accepted = domain_photograph(selected, domain);

            // A region that fits nothing is skipped.
            if (!accepted) {
                continue;
            }

            regions.push_back(*accepted);
            origins.push_back(selected);
            region_owners.push_back(key.first);
        }
    }

    // True when `region` usefully covers a receiver of floor `f`.
    [[nodiscard]] bool covers_floor(const EnvironmentProbe& region, unsigned f) const {
        // Each height.
        for (unsigned h = 0; h < kEnvironmentReceiverHeights.size(); ++h) {
            // Covered receivers count.
            if (environment_probe_coverage(region, environment_receiver_position(floors[f], h))
                >= kEnvironmentUsefulCoverage) {
                return true;
            }
        }

        return false;
    }

    // Lists the floors each region covers.
    void find_region_receivers() {
        receivers.assign(count, {});

        // Check the entire actual box domain, including compatible receivers which
        // were not linked by nearest-owner assignment. Sharing must not introduce leaks.
        for (unsigned r = 0; r < count; ++r) {
            // List the floors each region covers.
            for (unsigned f = 0; f < floors.size(); ++f) {
                // Only the floors it covers.
                if (covers_floor(regions[r], f)) {
                    receivers[r].push_back(f);
                }
            }
        }
    }

    // Returns capture `c`'s error per receiver for region `r`, or infinity when it cannot see the
    // region's capture or reach every receiver.
    [[nodiscard]] double pair_cost(unsigned c, unsigned r) const {
        // The capture must see the region's capture.
        if (c != r
            && !environment_capture_visible(
                scene,
                floors[origins[c]],
                regions[c].position,
                floors[origins[r]],
                regions[r].position,
                settings
            )) {
            return INFINITY;
        }

        double error = 0;
        bool valid = true;

        // Each receiver of the region.
        for (auto f : receivers[r]) {
            // Compatible and nearby.
            if (!environment_spaces_compatible(floors[origins[c]], floors[f])
                || !neighbourhoods.contains(origins[c], f, true)) {
                valid = false;
                break;
            }

            const double d = neighbourhoods.distance(origins[c], f);

            error += d * d;
        }

        // A valid pair costs its error per receiver.
        if (!valid) {
            return INFINITY;
        }

        return error / static_cast<double>(std::max(std::size_t(1), receivers[r].size()));
    }

    // Scores each capture for each region.
    void score_pairs() {
        costs.assign(count, std::vector<double>(count, INFINITY));

        // Score each capture for each region.
        for (unsigned c = 0; c < count; ++c) {
            // Against each region.
            for (unsigned r = 0; r < count; ++r) {
                costs[c][r] = pair_cost(c, r);
            }
        }
    }

    // Returns capture `c`'s gain and error over the coverage regions not yet `covered`.
    [[nodiscard]] std::pair<std::size_t, double> cover_gain(
        unsigned c, const std::vector<bool>& covered
    ) const {
        std::size_t gain = 0;
        double error = 0;

        // Its gain over uncovered regions.
        for (unsigned r = 0; r < coverage_count; ++r) {
            // Only reachable ones.
            if (!covered[r] && std::isfinite(costs[c][r])) {
                const auto weight = std::max(std::size_t(1), receivers[r].size());

                gain += weight;
                error += costs[c][r] * double(weight);
            }
        }

        return {gain, error};
    }

    // Deterministic weighted set cover. Capture count is the primary objective; graph-distance
    // error breaks ties in favour of a central photograph.
    void choose_cover() {
        std::vector<bool> covered(count);
        unsigned remaining = coverage_count;

        chosen.assign(count, false);

        // Pick captures until every region is covered.
        while (remaining) {
            unsigned best = ~0u;
            std::size_t best_gain = 0;
            double best_error = INFINITY;

            // Each capture.
            for (unsigned c = 0; c < count; ++c) {
                // Chosen ones are skipped.
                if (chosen[c]) {
                    continue;
                }

                const auto [gain, error] = cover_gain(c, covered);

                // Keep the best gain, then the least error.
                if (gain > best_gain || (gain && gain == best_gain && error < best_error)) {
                    best = c;
                    best_gain = gain;
                    best_error = error;
                }
            }

            // A region no capture can cover is an error.
            if (best == ~0u) {
                throw std::runtime_error("reflection region has no safe capture");
            }

            chosen[best] = true;

            // Mark what it covers.
            for (unsigned r = 0; r < coverage_count; ++r) {
                // Only reachable ones.
                if (!covered[r] && std::isfinite(costs[best][r])) {
                    covered[r] = true;
                    --remaining;
                }
            }
        }
    }

    // Returns each capture's error per floor.
    [[nodiscard]] std::vector<std::vector<float>> floor_errors() const {
        std::vector<std::vector<float>> errors(count, std::vector<float>(floors.size(), INFINITY));

        // Work out each capture's error per floor.
        for (unsigned c = 0; c < count; ++c) {
            // Against each region.
            for (unsigned r = 0; r < count; ++r) {
                // Unreachable pairs are skipped.
                if (!std::isfinite(costs[c][r])) {
                    continue;
                }

                // Each receiver.
                for (auto f : receivers[r]) {
                    const float d = neighbourhoods.distance(origins[c], f) / scale(f);

                    errors[c][f] = std::min(errors[c][f], d * d);
                }
            }
        }

        return errors;
    }

    // Returns how much capture `c` with `errors` would lower the area-weighted `best_error`.
    [[nodiscard]] double photograph_gain(
        unsigned c,
        const std::vector<std::vector<float>>& errors,
        const std::vector<float>& best_error
    ) const {
        double gain = 0;

        // Its gain over each floor.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // Only floors it improves.
            if (errors[c][f] < best_error[f]) {
                gain += floors[f].area * double(best_error[f] - errors[c][f]);
            }
        }

        return gain;
    }

    // Facility-location refinement: one photograph costs one nominal spacing square; receiver
    // error is area-weighted displacement / enclosure size. Evaluate physical receivers once, so
    // subdividing a region cannot increase its importance or manufacture a reason for another
    // capture.
    void add_photographs() {
        const auto errors = floor_errors();

        std::vector<float> best_error(floors.size(), INFINITY);
        unsigned photographs = 0;

        // The best error so far per floor.
        for (unsigned c = 0; c < count; ++c) {
            // Only chosen captures.
            if (!chosen[c]) {
                continue;
            }

            ++photographs;

            // Each floor.
            for (unsigned f = 0; f < floors.size(); ++f) {
                best_error[f] = std::min(best_error[f], errors[c][f]);
            }
        }

        // Add photographs while they help, up to the budget.
        while (photographs < options.maximum_probes) {
            unsigned best = ~0u;
            double best_gain = 0;

            // Each capture.
            for (unsigned c = 0; c < count; ++c) {
                // Chosen ones are skipped.
                if (chosen[c]) {
                    continue;
                }

                const double gain = photograph_gain(c, errors, best_error);

                const double radius = neighbourhoods.radius(origins[c]);
                const double net_gain = gain - radius * radius;

                // Keep the best net gain.
                if (net_gain > best_gain + 1e-5) {
                    best = c;
                    best_gain = net_gain;
                }
            }

            // No gain, stop.
            if (best == ~0u) {
                break;
            }

            chosen[best] = true;
            ++photographs;

            // Update the best error.
            for (unsigned f = 0; f < floors.size(); ++f) {
                best_error[f] = std::min(best_error[f], errors[best][f]);
            }
        }
    }

    // Keeps each chosen capture as a photograph.
    void keep_chosen() {
        compact.assign(count, ~0u);

        report.influence_owners.clear();
        report.influence_captures.clear();
        report.capture_positions.clear();
        report.submerged_captures.clear();

        // Keep each chosen capture.
        for (unsigned c = 0; c < count; ++c) {
            // Only chosen ones.
            if (!chosen[c]) {
                continue;
            }

            compact[c] = unsigned(captures.size());

            // Record underwater captures.
            if (floors[origins[c]].underwater) {
                report.submerged_captures.push_back(compact[c]);
            }

            captures.push_back(regions[c]);
            owners.push_back(region_owners[c]);
            report.capture_positions.push_back(regions[c].position);
        }
    }

    // Returns the cheapest chosen capture for region `r`, or ~0u.
    [[nodiscard]] unsigned cheapest_capture(unsigned r) const {
        unsigned best = ~0u;
        double error = INFINITY;

        // Each capture.
        for (unsigned c = 0; c < count; ++c) {
            // Only chosen and cheaper.
            if (chosen[c] && costs[c][r] < error) {
                best = c;
                error = costs[c][r];
            }
        }

        return best;
    }

    // Returns region `r`'s projection box, grown to its whole useful domain.
    [[nodiscard]] EnvironmentProjection region_projection(unsigned r) const {
        // Retain the region's geometry proxy instead of substituting the chosen
        // photograph's unrelated proxy. Include the complete useful domain so
        // no supported receiver silently falls back to unprojected reflections.
        EnvironmentProjection projection{
            regions[r].frame, regions[r].projection_minimum, regions[r].projection_maximum
        };

        // Per axis.
        for (unsigned a = 0; a < 3; ++a) {
            // The shader selects influence with an offset receiver but projects
            // from the original surface. Match its half-unit offset bound.
            projection.minimum[a] = std::min(projection.minimum[a], regions[r].minimum[a] - .5f);
            projection.maximum[a] = std::max(projection.maximum[a], regions[r].maximum[a] + .5f);
        }

        return projection;
    }

    // Gives each region its cheapest photograph.
    void assign_influences() {
        influences.clear();
        report.capture_projections.clear();

        // Give each region its cheapest capture.
        for (unsigned r = 0; r < count; ++r) {
            const auto best = cheapest_capture(r);

            // Regions without one are skipped.
            if (best == ~0u) {
                continue;
            }

            // Optional medoid patches are useful only when a newly considered
            // photograph actually wins them; borrowed copies add no new quality.
            if (r >= coverage_count && best < coverage_count) {
                continue;
            }

            const unsigned capture = compact[best];

            report.influence_captures.push_back(capture);
            report.influence_owners.push_back(region_owners[r]);
            const auto projection = region_projection(r);

            influences.push_back(
                {capture, regions[r].frame, regions[r].minimum, regions[r].maximum, projection}
            );
            auto diagnostic = regions[r];

            diagnostic.projection_minimum = projection.minimum;
            diagnostic.projection_maximum = projection.maximum;
            report.capture_projections.push_back(diagnostic);
        }
    }

    // Distance reassignment can make an earlier greedy choice unnecessary. Store/filter only
    // photographs still referenced by a region.
    void drop_unused() {
        std::vector<bool> used(captures.size());

        // Mark the captures in use.
        for (const auto& region : influences) {
            used[region.capture] = true;
        }

        std::vector<unsigned> remap(captures.size());
        unsigned write = 0;

        // Keep each capture in use.
        for (unsigned i = 0; i < captures.size(); ++i) {
            // Unused ones are dropped.
            if (!used[i]) {
                continue;
            }

            remap[i] = write;
            captures[write] = captures[i];
            owners[write] = owners[i];
            ++write;
        }

        captures.resize(write);
        owners.resize(write);

        // Remap each region.
        for (auto& region : influences) {
            region.capture = remap[region.capture];
        }

        // Remap the influence captures.
        for (auto& id : report.influence_captures) {
            id = remap[id];
        }

        std::erase_if(report.submerged_captures, [&](unsigned id) { return !used[id]; });

        // Remap the underwater captures.
        for (auto& id : report.submerged_captures) {
            id = remap[id];
        }

        report.capture_positions.clear();

        // Record each capture's position.
        for (const auto& capture : captures) {
            report.capture_positions.push_back(capture.position);
        }
    }

    // Reassigns each receiver to the photographs whose boxes cover it.
    void reassign_receivers() {
        std::vector<EnvironmentProbe> influence_boxes;

        // Make a box for each region.
        for (const auto& region : influences) {
            EnvironmentProbe box;

            box.frame = region.frame;
            box.minimum = region.minimum;
            box.maximum = region.maximum;
            influence_boxes.push_back(box);
        }

        // Reassign each receiver.
        for (auto& receiver : report.receivers) {
            receiver.probes.clear();

            // Each region.
            for (unsigned r = 0; r < influences.size(); ++r) {
                // Covered receivers use its capture.
                if (environment_probe_coverage(influence_boxes[r], receiver.position)
                    >= kEnvironmentUsefulCoverage) {
                    receiver.probes.push_back(influences[r].capture);
                }
            }

            std::sort(receiver.probes.begin(), receiver.probes.end());
            receiver.probes.erase(
                std::unique(receiver.probes.begin(), receiver.probes.end()), receiver.probes.end()
            );
        }
    }

    // Selects the photographs.
    std::vector<EnvironmentProbe> run() {
        add_domain_regions();
        count = unsigned(regions.size());
        find_region_receivers();
        score_pairs();
        choose_cover();
        add_photographs();
        keep_chosen();
        assign_influences();
        drop_unused();
        reassign_receivers();

        report.unpruned_probes =
            std::max(report.unpruned_probes, coverage_count) + count - coverage_count;
        report.pruned_probes = report.unpruned_probes - unsigned(influences.size());
        report.capture_bounds.clear();

        // Make a box for each region.
        for (const auto& region : influences) {
            EnvironmentProbe box;

            box.frame = region.frame;
            box.minimum = region.minimum;
            box.maximum = region.maximum;
            report.capture_bounds.push_back(box);
        }

        report.owners = std::move(owners);

        return captures;
    }
};
}  // namespace

// NOLINTNEXTLINE(readability-function-size): nine inputs, an API placement and tests call
std::vector<EnvironmentProbe> select_environment_captures(
    const Scene& scene,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    std::span<const EnvironmentFloor> floors,
    std::span<const EnvironmentProbe> coverage_regions,
    std::span<const unsigned> coverage_origins,
    EnvironmentNeighbourhoods& neighbourhoods,
    EnvironmentPlacementReport& report,
    std::vector<EnvironmentInfluence>& influences
) {
    std::vector<EnvironmentProbe> regions(coverage_regions.begin(), coverage_regions.end());
    std::vector<unsigned> origins(coverage_origins.begin(), coverage_origins.end());
    const unsigned coverage_count = unsigned(regions.size());

    CaptureSelection selection{
        scene,
        settings,
        options,
        floors,
        neighbourhoods,
        report,
        influences,
        std::move(regions),
        std::move(origins),
        coverage_count,
        report.owners
    };

    return selection.run();
}
}  // namespace openrac::lighting::bake_detail
