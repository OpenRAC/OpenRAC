// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The volume fit (spatial_volume_fit.h): boxes fitted to the watershed's basins within the level's
// probe and grid budgets.

#include "enhanced/lighting/spatial_volume_fit.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <tuple>

#include "common/log.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/probe_fit.h"

namespace openrac::lighting::bake_detail {
SpatialVolumeFitData::SpatialVolumeFitData(const SpatialWatershed& field) : m_field(field) {
    // Tiled links are copied into one list.
    if (field.uses_tiled_links()) {
        // Reuse the allowance for the two radix buffers, which have already been released.
        // Scatter from global link order to reproduce the incidence order at both endpoints.
        m_neighbours.resize(field.incident.size());
        auto cursor = field.offsets;
        const auto count = field.link_count();

        // Copy each link.
        for (unsigned i = 0; i < count; ++i) {
            const auto edge = field.link(i);

            m_neighbours[cursor[edge.a]++] = edge.b;
            m_neighbours[cursor[edge.b]++] = edge.a;
        }
    }

    m_sorted.resize(field.cells.size());
    std::iota(m_sorted.begin(), m_sorted.end(), 0u);
    std::stable_sort(m_sorted.begin(), m_sorted.end(), [&](unsigned a, unsigned b) {
        return field.cells[a].position[0] < field.cells[b].position[0];
    });
    m_weights.resize(field.cells.size());

    // Find the shortest step between neighbouring cells.
    for (unsigned i = 0; i < field.cells.size(); ++i) {
        const auto& cell = field.cells[i];
        const auto& span = field.spans[cell.span];
        float step = 2;

        // Each neighbour.
        for (auto j : neighbours(i)) {
            const auto p = field.cells[j].position;
            const auto delta = add(p, mul(cell.position, -1));
            const auto lateral = add(delta, mul(span.up, -dot(delta, span.up)));
            const float d = std::hypot(lateral[0], lateral[1], lateral[2]);

            // Coincident cells are skipped.
            if (d > .001f) {
                step = std::min(step, d);
            }
        }

        const float height = float(
            (span.top - span.bottom) / std::max(1., std::ceil(double(span.top - span.bottom)))
        );
        m_weights[i] = step * step * height;
    }
}

namespace {
double product(Float3 p) {
    return double(p[0]) * p[1] * p[2];
}

// The world bounds of `box`'s corners.
std::array<Float3, 2> world_bounds(const SpatialFittedVolume& box) {
    Float3 lo{INFINITY, INFINITY, INFINITY};
    Float3 hi{-INFINITY, -INFINITY, -INFINITY};

    // Each corner of the box.
    for (unsigned i = 0; i < 8; ++i) {
        auto p = box.origin;
        Float3 q{};

        // Per axis.
        for (unsigned k = 0; k < 3; ++k) {
            // Set bits pick the far side.
            if (i & (1 << k)) {
                q[k] = box.extent[k];
            }
        }

        p = add(p, box.frame.to_world(q));

        // Grow the bounds per axis.
        for (unsigned k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }

    return {lo, hi};
}

// The cell offsets around a cube, X outermost, without the centre.
std::vector<Float3> cube_directions() {
    std::vector<Float3> result;

    // Each offset, Z fastest.
    for (int k = 0; k < 27; ++k) {
        const int x = k / 9 - 1;
        const int y = k / 3 % 3 - 1;
        const int z = k % 3 - 1;

        // All but the centre.
        if (!x && !y && !z) {
            continue;
        }

        result.push_back({float(x), float(y), float(z)});
    }

    return result;
}

// The support point farthest along `direction` from the first one.
Float3 farthest_along(std::span<const Float3> support, Float3 direction) {
    auto best = support.front();
    float value = -INFINITY;

    // Find the farthest support point along the direction.
    for (auto p : support) {
        const auto score = dot(add(p, mul(support.front(), -1)), direction);

        // Keep the farthest.
        if (score > value) {
            value = score;
            best = p;
        }
    }

    return best;
}

// How complex frame `f` is: a rolled frame is the most complex.
int frame_complexity(ProbeFrame f) {
    // A rolled frame is the most complex.
    if (std::abs(f.roll[1]) > .001f) {
        return 2;
    }

    return std::abs(f.pitch[1]) > .001f || std::abs(f.axis[1]) > .001f ? 1 : 0;
}

// A cost-ordered flood that queues a cell again only for a cheaper visit.
struct CheapestVisits {
    using Visit = std::tuple<float, unsigned, unsigned>;

    std::priority_queue<Visit, std::vector<Visit>, std::greater<Visit>> pending;  // Queued visits.
    std::vector<std::pair<float, unsigned>> best_visit;  // Best queued visit of each cell.

    // Sized for `count` cells.
    explicit CheapestVisits(std::size_t count) : best_visit(count, {INFINITY, ~0u}) {}

    // Queues `cell` for `group` at `cost`.
    void enqueue(float cost, unsigned group, unsigned cell) {
        const auto visit = std::pair{cost, group};

        // Any worse visit would be popped after this cell has already been claimed.
        if (visit < best_visit[cell]) {
            best_visit[cell] = visit;
            pending.emplace(cost, group, cell);
        }
    }
};

// The padded local bounds of some points, and their largest coordinate.
struct PaddedBounds {
    Float3 lo{INFINITY, INFINITY, INFINITY};     // Low corner.
    Float3 hi{-INFINITY, -INFINITY, -INFINITY};  // High corner.
    float coordinate_scale = 1;                  // Largest coordinate.
};

class Fitter {
    const SpatialVolumeFitData& m_data;
    const SpatialWatershed& m_field;
    const SpatialVolumeFitSettings& m_options;
    std::span<const unsigned> m_sorted;
    std::span<const float> m_weights;
    double m_unit_volume;

public:
    Fitter(const SpatialVolumeFitData& input, const SpatialVolumeFitSettings& o)
        : m_data(input),
          m_field(input.field()),
          m_options(o),
          m_sorted(input.sorted_cells()),
          m_weights(input.cell_weights()),
          m_unit_volume(product(o.spacing)) {}

    [[nodiscard]] SpatialFittedVolume bounds(
        std::span<const Float3> points, ProbeFrame frame, unsigned basin
    ) const {
        SpatialFittedVolume box;

        box.basin = basin;
        box.frame = frame;
        const auto anchor = points.front();

        const auto [lo, hi, coordinate_scale] = padded_bounds(points, frame, anchor);

        box.feasible = true;
        Float3 origin = lo;

        // The extent per axis.
        for (unsigned k = 0; k < 3; ++k) {
            box.extent[k] = hi[k] - lo[k];

            // GI boxes snap to the probe spacing.
            if (m_options.kind == SpatialVolumeKind::Gi) {
                const double tolerance = std::max(
                    1e-5,
                    double(coordinate_scale) * std::numeric_limits<float>::epsilon() * 4
                        / m_options.spacing[k]
                );
                const double count =
                    std::ceil(double(box.extent[k]) / m_options.spacing[k] - tolerance) + 3;

                // Grids are capped at a million probes.
                if (count > 1000000) {
                    throw std::runtime_error("spatial fitted grid is too large");
                }

                box.dimensions[k] = std::max(3u, unsigned(count));
                box.extent[k] = float(box.dimensions[k] - 1) * m_options.spacing[k];
                origin[k] = (lo[k] + hi[k] - box.extent[k]) * .5f;
                box.feasible &= box.dimensions[k] <= m_options.maximum_dimension;
            } else {
                box.feasible &= box.extent[k] <= m_options.maximum_extent;
            }
        }

        box.origin = add(anchor, frame.to_world(origin));
        box.volume = product(box.extent);
        score(box);

        return box;
    }

    void measure(SpatialFittedVolume& box) const {
        const auto [lo, hi] = world_bounds(box);

        const auto start =
            std::lower_bound(m_sorted.begin(), m_sorted.end(), lo[0], [&](unsigned i, float x) {
                return m_field.cells[i].position[0] < x;
            });

        // Each cell in the X range.
        for (auto it = start; it != m_sorted.end() && m_field.cells[*it].position[0] <= hi[0];
             ++it) {
            const auto& c = m_field.cells[*it];

            // Cells outside the Y and Z range are skipped.
            if (c.position[1] < lo[1] || c.position[1] > hi[1] || c.position[2] < lo[2]
                || c.position[2] > hi[2]) {
                continue;
            }

            const auto p = box.frame.to_local(add(c.position, mul(box.origin, -1)));
            bool inside = true;

            // Inside on every axis.
            for (unsigned k = 0; k < 3; ++k) {
                inside &= p[k] >= 0 && p[k] <= box.extent[k];
            }

            // Count the occupied volume of cells inside.
            if (inside) {
                // The box's own basin counts as occupied.
                if (c.basin == box.basin) {
                    box.occupied_volume += m_weights[*it];
                } else {
                    box.foreign_volume += m_weights[*it];
                }
            }
        }

        box.score += 2 * box.foreign_volume / m_unit_volume;
    }

    [[nodiscard]] SpatialFittedVolume fit(
        std::span<const unsigned> cells,
        unsigned basin,
        std::span<const ProbeFrame> seeds = {},
        bool refine = true
    ) const {
        const auto support = support_points(cells);
        std::vector<Float3> points;

        // Refining searches the 26 directions around a cube.
        if (refine) {
            // Each direction.
            for (const auto direction : cube_directions()) {
                points.push_back(farthest_along(support, direction));
            }
        }

        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());
        SpatialFittedVolume best = bounds(support, {}, basin);

        measure(best);

        // Try each seed frame.
        for (const auto frame : seeds) {
            consider(best, support, frame, basin);
        }

        // Refining searches more frames.
        if (refine && points.size() > 1) {
            refine_frame(best, support, points, seeds, basin);
        }

        best.cells.assign(cells.begin(), cells.end());
        const auto centre = add(best.origin, best.frame.to_world(mul(best.extent, .5f)));

        best.representative = m_field.cells[nearest_cell(cells, centre)].position;

        return best;
    }

    using ProjectedCell = std::pair<float, unsigned>;

    [[nodiscard]] std::vector<ProjectedCell> project_cut_axis(
        const SpatialFittedVolume& box, unsigned axis
    ) const {
        std::vector<ProjectedCell> ordered;

        ordered.reserve(box.cells.size());

        // Order the box's cells along the axis.
        for (auto i : box.cells) {
            ordered.push_back(
                {box.frame.to_local(add(m_field.cells[i].position, mul(box.origin, -1)))[axis], i}
            );
        }

        std::stable_sort(ordered.begin(), ordered.end());

        return ordered;
    }

    [[nodiscard]] std::vector<std::vector<unsigned>> cut(
        std::span<const unsigned> cells, std::span<const ProjectedCell> ordered, float fraction
    ) const {
        const float plane =
            ordered[std::min(ordered.size() - 1, std::size_t(double(ordered.size()) * fraction))]
                .first;
        std::vector<int> side(m_field.cells.size(), -1);

        // Split them at the plane.
        for (const auto [p, i] : ordered) {
            side[i] = p < plane ? 0 : 1;
        }

        auto groups = connected_groups(cells, side);

        // A cut that leaves one group fails.
        if (groups.size() < 2) {
            return {};
        }

        // Many small groups are regrown from two seeds.
        if (groups.size() > 2 && ordered.front().first < ordered.back().first) {
            // A plane can leave many little islands around holes or bends.
            // Grow two connected pieces from its extrema instead of consuming
            // the whole volume budget with those disconnected fragments.
            auto connected = regrow(ordered, plane);

            // The cut works when both sides are connected, non-empty and cover every cell.
            if (connected[0].size() + connected[1].size() == cells.size() && !connected[0].empty()
                && !connected[1].empty()) {
                return connected;
            }
        }

        return groups;
    }

    // The padded local bounds in `frame` of `points` relative to `anchor`.
    [[nodiscard]] PaddedBounds padded_bounds(
        std::span<const Float3> points, ProbeFrame frame, Float3 anchor
    ) const {
        PaddedBounds result;
        auto& lo = result.lo;
        auto& hi = result.hi;
        auto& coordinate_scale = result.coordinate_scale;

        // Find the largest coordinate.
        for (auto point : points) {
            // Each value.
            for (auto value : point) {
                coordinate_scale = std::max(coordinate_scale, std::abs(value));
            }

            const auto p = frame.to_local(add(point, mul(anchor, -1)));

            // Grow the padded bounds per axis.
            for (unsigned k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], p[k] - m_options.padding);
                hi[k] = std::max(hi[k], p[k] + m_options.padding);
            }
        }

        return result;
    }

    // Scores `box` by its resources and how far each axis is over its limit.
    void score(SpatialFittedVolume& box) const {
        double resource = box.volume / m_unit_volume;
        double overflow = 0;

        // GI counts probes; reflections count volume.
        if (m_options.kind == SpatialVolumeKind::Gi) {
            resource = double(box.dimensions[0]) * box.dimensions[1] * box.dimensions[2];
        }

        // Add how far each axis is over its limit.
        for (unsigned k = 0; k < 3; ++k) {
            overflow += std::max(
                0.,
                m_options.kind == SpatialVolumeKind::Gi
                    ? double(box.dimensions[k]) / m_options.maximum_dimension - 1
                    : double(box.extent[k]) / m_options.maximum_extent - 1
            );
        }

        box.score = resource + m_options.volume_cost + resource * overflow * 10;
    }

    // The positions of `cells`, plus the midpoints of their edges leaving the set.
    [[nodiscard]] std::vector<Float3> support_points(std::span<const unsigned> cells) const {
        std::vector<Float3> support;
        std::vector<bool> member(m_field.cells.size());

        // Mark the members.
        for (auto i : cells) {
            member[i] = true;
        }

        // Their positions support the box.
        for (auto i : cells) {
            support.push_back(m_field.cells[i].position);

            // Shared graph-edge midpoints plus the blend margin prevent seams
            // between independently rotated boxes and adjacent basin volumes.
            for (auto j : m_data.neighbours(i)) {
                // Neighbours outside the set support it too.
                if (!member[j]) {
                    support.push_back(
                        mul(add(m_field.cells[i].position, m_field.cells[j].position), .5f)
                    );
                }
            }
        }

        return support;
    }

    // Keeps the box in `frame` as `best` when it is feasible over an infeasible one, or scores
    // better after the frame's complexity.
    void consider(
        SpatialFittedVolume& best, std::span<const Float3> support, ProbeFrame frame, unsigned basin
    ) const {
        auto box = bounds(support, frame, basin);

        measure(box);
        const int a = frame_complexity(frame);
        const int b = frame_complexity(best.frame);

        const double tolerance = .005 * std::max(1., best.score - m_options.volume_cost);

        // A feasible box beats an infeasible one; otherwise compare scores with tolerance.
        if ((box.feasible && !best.feasible)
            || (box.feasible == best.feasible
                && ((a > b && box.score < best.score - tolerance)
                    || (a == b && box.score < best.score - 1e-6)
                    || (a < b && box.score <= best.score + tolerance)))) {
            best = std::move(box);
        }
    }

    // Search against the coreset; the objective includes real padding and GI grid quantisation,
    // rather than an unpadded continuous OBB.
    void refine_frame(
        SpatialFittedVolume& best,
        std::span<const Float3> support,
        std::span<const Float3> points,
        std::span<const ProbeFrame> seeds,
        unsigned basin
    ) const {
        const auto cost = [&](ProbeFrame frame) {
            return bounds(points, frame, basin).score;
        };
        const auto simple = search_probe_frame(points, cost, seeds, true, false);

        consider(best, support, simple, basin);

        const auto baseline = best;
        const std::array<ProbeFrame, 1> starting{simple};
        const auto full = search_probe_frame(points, cost, starting, true, true);
        auto rolled = bounds(support, full, basin);

        measure(rolled);

        // Near-equivalent fits retain the simpler frame. This also avoids
        // spending probes on insignificant roll or lattice-rounding noise.
        if ((rolled.feasible && !baseline.feasible)
            || (rolled.feasible == baseline.feasible
                && rolled.score
                       < baseline.score
                             - .005 * std::max(1., baseline.score - m_options.volume_cost))) {
            best = std::move(rolled);
        }
    }

    // The cell of `cells` nearest `centre`.
    [[nodiscard]] unsigned nearest_cell(std::span<const unsigned> cells, Float3 centre) const {
        unsigned representative = cells.front();
        float closest = INFINITY;

        // Find the cell nearest the centre.
        for (auto i : cells) {
            const auto d = add(m_field.cells[i].position, mul(centre, -1));
            const auto distance = dot(d, d);

            // Keep the nearest.
            if (distance < closest) {
                closest = distance;
                representative = i;
            }
        }

        return representative;
    }

    // Group each side of `side` into connected parts, consuming it.
    [[nodiscard]] std::vector<std::vector<unsigned>> connected_groups(
        std::span<const unsigned> cells, std::vector<int>& side
    ) const {
        std::vector<std::vector<unsigned>> groups;

        // Group each side into connected parts.
        for (auto i : cells) {
            // Cells already grouped are skipped.
            if (side[i] < 0) {
                continue;
            }

            const auto group = side[i];

            groups.push_back({i});
            side[i] = -1;
            flood_side(side, group, groups.back());
        }

        return groups;
    }

    // Flood `group`'s side of `side` from its first cell, consuming it.
    void flood_side(std::vector<int>& side, int group, std::vector<unsigned>& cells) const {
        // Flood the group.
        for (unsigned head = 0; head < cells.size(); ++head) {
            // Each neighbour.
            for (auto j : m_data.neighbours(cells[head])) {
                // Same side and not yet grouped.
                if (side[j] == group) {
                    side[j] = -1;
                    cells.push_back(j);
                }
            }
        }
    }

    // A plane can leave many little islands around holes or bends. Grow two connected pieces from
    // its extrema instead of consuming the whole volume budget with those disconnected fragments.
    [[nodiscard]] std::vector<std::vector<unsigned>> regrow(
        std::span<const ProjectedCell> ordered, float plane
    ) const {
        std::vector<int> desired(m_field.cells.size(), -1);
        std::vector<int> owner(m_field.cells.size(), -1);

        // Each cell's preferred side.
        for (const auto [p, i] : ordered) {
            desired[i] = p < plane ? 0 : 1;
        }

        CheapestVisits visits(m_field.cells.size());

        visits.enqueue(0, 0, ordered.front().second);
        visits.enqueue(0, 1, ordered.back().second);

        std::vector<std::vector<unsigned>> connected(2);

        // Grow both sides by cost.
        while (!visits.pending.empty()) {
            const auto [cost, g, i] = visits.pending.top();
            visits.pending.pop();

            // Owned cells are skipped.
            if (owner[i] >= 0) {
                continue;
            }

            owner[i] = int(g);
            connected[g].push_back(i);

            // Each neighbour.
            for (auto j : m_data.neighbours(i)) {
                // Unowned cells of the box.
                if (desired[j] >= 0 && owner[j] < 0) {
                    const auto d =
                        add(m_field.cells[j].position, mul(m_field.cells[i].position, -1));
                    visits.enqueue(
                        cost + std::sqrt(dot(d, d)) * (desired[j] == int(g) ? .25f : 1.f), g, j
                    );
                }
            }
        }

        return connected;
    }

    [[nodiscard]] bool adjacent(const SpatialFittedVolume& a, const SpatialFittedVolume& b) const {
        std::vector<bool> marked(m_field.cells.size());

        // Mark the first part's cells.
        for (auto i : a.cells) {
            marked[i] = true;
        }

        // Check the second part's neighbours.
        for (auto i : b.cells) {
            // Each neighbour.
            for (auto j : m_data.neighbours(i)) {
                // A shared neighbour makes them adjacent.
                if (marked[j]) {
                    return true;
                }
            }
        }

        return false;
    }
};

// The fit settings must be finite and within the format's limits.
void check_fit_settings(
    const SpatialVolumeFitSettings& options, bool gi, unsigned format_limit, unsigned volume_limit
) {
    // Every setting must be in range.
    if (!std::isfinite(options.padding) || options.padding <= 0
        || !std::isfinite(options.maximum_extent) || options.maximum_extent <= 0
        || options.maximum_dimension < 3 || (!gi && options.maximum_parts == 0)
        || options.maximum_parts > format_limit || volume_limit > format_limit
        || !std::isfinite(options.volume_cost) || options.volume_cost < 0) {
        throw std::runtime_error("invalid spatial volume fit settings");
    }

    // Each spacing.
    for (auto step : options.spacing) {
        // Must be finite and positive.
        if (!std::isfinite(step) || step <= 0) {
            throw std::runtime_error("invalid spatial volume spacing");
        }
    }
}

// The volumes fitted to one basin.
struct BasinFit {
    double single_box_volume = 0;            // Volume of one box over the whole basin.
    std::vector<SpatialFittedVolume> parts;  // Its parts.
};

// A cut of a part into groups, ranked by overflow and then score.
struct CutProposal {
    std::pair<unsigned, double> rank;           // Worst overflow, then total score.
    std::vector<std::vector<unsigned>> groups;  // Cells of each group.
};

// Fits the parts of one basin at a time.
struct BasinFitter {
    const Fitter& fitter;                     // Box fits.
    bool gi = false;                          // GI rather than reflection.
    const SpatialVolumeFitSettings& options;  // Limits.
    unsigned part_limit = 0;                  // Parts per basin.

    // How many probes `part` is over the axis limit, for GI.
    [[nodiscard]] unsigned overflow(const SpatialFittedVolume& part) const {
        return gi && !part.feasible
                   ? *std::max_element(part.dimensions.begin(), part.dimensions.end())
                         - options.maximum_dimension
                   : 0u;
    }

    // Fits `basin`, of `cells`, into `result`.
    void fit(unsigned basin, const std::vector<unsigned>& cells, BasinFit& result) const {
        auto root = fitter.fit(cells, basin);

        auto& [single_box_volume, parts] = result;
        single_box_volume = root.volume;
        parts.push_back(std::move(root));
        bool changed = true;

        // Split infeasible parts until none change or the limit is reached.
        while (changed && parts.size() < part_limit) {
            changed = split_once(basin, parts);
        }

        warn_oversized(basin, cells.size(), parts);
        merge_adjacent(basin, parts);
    }

private:
    // Splits the first infeasible part that a cut improves; false when none does.
    bool split_once(unsigned basin, std::vector<SpatialFittedVolume>& parts) const {
        std::vector<unsigned> pending;

        // Gather the infeasible parts.
        for (unsigned part = 0; part < parts.size(); ++part) {
            // Only infeasible ones.
            if (!parts[part].feasible) {
                pending.push_back(part);
            }
        }

        // GI splits the largest parts first.
        if (gi) {
            std::stable_sort(pending.begin(), pending.end(), [&](auto a, auto b) {
                return overflow(parts[a]) > overflow(parts[b]);
            });
        }

        // Split each pending part.
        for (const auto part : pending) {
            // Stop at the first split.
            if (split_part(basin, parts, part)) {
                return true;
            }
        }

        return false;
    }

    // Replaces part `part` with the best refit of its cuts; false when no cut fits.
    bool split_part(unsigned basin, std::vector<SpatialFittedVolume>& parts, unsigned part) const {
        const std::array<ProbeFrame, 1> seed{parts[part].frame};
        auto replacement = refit_best(basin, propose_cuts(basin, parts, part), seed);

        // Replace the part with the first child.
        if (!replacement.empty()) {
            parts[part] = std::move(replacement.front());

            // And add the rest.
            for (unsigned i = 1; i < replacement.size(); ++i) {
                parts.push_back(std::move(replacement[i]));
            }

            return true;
        }

        return false;
    }

    // Cuts part `part` along each axis at five fractions, ranked best first.
    [[nodiscard]] std::vector<CutProposal> propose_cuts(
        unsigned basin, const std::vector<SpatialFittedVolume>& parts, unsigned part
    ) const {
        const auto& parent = parts[part];
        std::vector<CutProposal> proposals;
        const std::array<ProbeFrame, 1> seed{parent.frame};

        // Try a cut along each axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            const auto ordered = fitter.project_cut_axis(parent, axis);

            // At five fractions.
            for (const float fraction : {.2f, .35f, .5f, .65f, .8f}) {
                auto groups = fitter.cut(parent.cells, ordered, fraction);

                // Cuts that fail or pass the limit are skipped.
                if (groups.empty() || parts.size() + groups.size() - 1 > part_limit) {
                    continue;
                }

                std::pair<unsigned, double> rank{};

                // Fit each group.
                for (const auto& group : groups) {
                    const auto child = fitter.fit(group, basin, seed, false);

                    rank.first = std::max(rank.first, overflow(child));
                    rank.second += child.score;
                }

                proposals.push_back({rank, std::move(groups)});
            }
        }

        std::stable_sort(proposals.begin(), proposals.end(), [](const auto& a, const auto& b) {
            return a.rank < b.rank;
        });

        return proposals;
    }

    // Refit the two best proposals and return the children of the better one.
    [[nodiscard]] std::vector<SpatialFittedVolume> refit_best(
        unsigned basin, const std::vector<CutProposal>& proposals, std::span<const ProbeFrame> seed
    ) const {
        std::pair<unsigned, double> best{~0u, INFINITY};
        std::vector<SpatialFittedVolume> replacement;

        // Refit the two best proposals.
        for (unsigned p = 0; p < std::min<std::size_t>(2, proposals.size()); ++p) {
            std::vector<SpatialFittedVolume> children;
            std::pair<unsigned, double> rank{};

            // Each group of the proposal.
            for (const auto& group : proposals[p].groups) {
                children.push_back(fitter.fit(group, basin, seed));
                rank.first = std::max(rank.first, overflow(children.back()));
                rank.second += children.back().score;
            }

            // Keep the best rank.
            if (rank < best) {
                best = rank;
                replacement = std::move(children);
            }
        }

        return replacement;
    }

    // Warn when GI reaches the part limit with parts still too large.
    void warn_oversized(
        unsigned basin, std::size_t cells, const std::vector<SpatialFittedVolume>& parts
    ) const {
        // Only GI at the part limit.
        if (gi && parts.size() == part_limit) {
            const auto oversized = std::count_if(parts.begin(), parts.end(), [](const auto& part) {
                return !part.feasible;
            });

            // Only when some are.
            if (oversized) {
                log::info(
                    "layered GI split: basin {} ({} cells) reached {} parts with {} oversized "
                    "grids",
                    basin,
                    cells,
                    parts.size(),
                    oversized
                );
            }
        }
    }

    // Adjacent parts can become redundant after independent rotations.
    void merge_adjacent(unsigned basin, std::vector<SpatialFittedVolume>& parts) const {
        bool merged = true;

        // Merge adjacent parts while any merge works.
        while (merged) {
            merged = false;

            // Each part.
            for (unsigned a = 0; a < parts.size() && !merged; ++a) {
                merged = merge_with_later(basin, parts, a);
            }
        }
    }

    // Merges part `a` with the first adjacent later part whose merge is feasible.
    bool merge_with_later(
        unsigned basin, std::vector<SpatialFittedVolume>& parts, unsigned a
    ) const {
        // Against each later one.
        for (unsigned b = a + 1; b < parts.size(); ++b) {
            // Only adjacent parts.
            if (!fitter.adjacent(parts[a], parts[b])) {
                continue;
            }

            auto cells = parts[a].cells;

            cells.insert(cells.end(), parts[b].cells.begin(), parts[b].cells.end());
            const std::array<ProbeFrame, 2> seeds{parts[a].frame, parts[b].frame};
            auto combined = fitter.fit(cells, basin, seeds);

            // Keep a feasible merge.
            if (combined.feasible) {
                parts[a] = std::move(combined);
                parts.erase(parts.begin() + b);
                return true;
            }
        }

        return false;
    }
};

// Preserve basin order, including the order of floating-point totals and volume IDs.
void add_fits(SpatialVolumePlan& plan, std::vector<BasinFit>& fitted) {
    const auto& options = plan.settings;

    // Each basin.
    for (auto& [single_box_volume, parts] : fitted) {
        plan.single_box_volume += single_box_volume;

        // Sum the plan's cost.
        for (auto& box : parts) {
            // GI counts probes.
            if (options.kind == SpatialVolumeKind::Gi) {
                plan.estimated_probes +=
                    std::uint64_t(box.dimensions[0]) * box.dimensions[1] * box.dimensions[2];
            }

            plan.fitted_volume += box.volume;
            plan.over_budget += !box.feasible;
            plan.volumes.push_back(std::move(box));
        }
    }
}

// Counts the cells inside their box.
unsigned covered_cells(const SpatialWatershed& field, const SpatialVolumePlan& plan) {
    std::vector<bool> covered(field.cells.size());

    // Check every cell is inside its box.
    for (const auto& box : plan.volumes) {
        // Each cell.
        for (auto i : box.cells) {
            const auto p = box.frame.to_local(add(field.cells[i].position, mul(box.origin, -1)));
            bool inside = true;

            // Per axis.
            for (unsigned k = 0; k < 3; ++k) {
                inside &= p[k] >= -.001f && p[k] <= box.extent[k] + .001f;
            }

            covered[i] = inside;
        }
    }

    return unsigned(std::count(covered.begin(), covered.end(), true));
}
}  // namespace

SpatialVolumePlan fit_spatial_volumes(
    const SpatialWatershed& field,
    const SpatialVolumeFitSettings& options,
    const BakeExecution& execution
) {
    return fit_spatial_volumes(SpatialVolumeFitData(field), options, execution);
}

SpatialVolumePlan fit_spatial_volumes(
    const SpatialVolumeFitData& data,
    const SpatialVolumeFitSettings& options,
    const BakeExecution& execution
) {
    const auto& field = data.field();
    const bool gi = options.kind == SpatialVolumeKind::Gi;
    const unsigned format_limit = gi ? 1024 : 512;
    const unsigned volume_limit = options.maximum_volumes ? options.maximum_volumes : format_limit;

    check_fit_settings(options, gi, format_limit, volume_limit);

    SpatialVolumePlan plan;

    plan.settings = options;
    const Fitter fitter(data, options);
    std::vector<std::vector<unsigned>> basins(field.basins.size());

    // Group the cells by basin.
    for (unsigned i = 0; i < field.cells.size(); ++i) {
        basins.at(field.cells[i].basin).push_back(i);
    }

    const auto nonempty =
        unsigned(std::count_if(basins.begin(), basins.end(), [](const auto& cells) {
            return !cells.empty();
        }));
    // Independent fits can borrow the spare capacity, while the assembled plan must
    // still fit the shared budget. Keep one slot for each other nonempty basin.
    const auto gi_allowance = 1 + volume_limit - std::min(volume_limit, nonempty);

    const auto gi_limit =
        options.maximum_parts ? std::min(options.maximum_parts, gi_allowance) : gi_allowance;
    const auto part_limit = gi ? gi_limit : options.maximum_parts;

    const BasinFitter splitter{fitter, gi, options, part_limit};

    std::vector<BasinFit> fitted(basins.size());

    parallel_bake_indices(basins.size(), execution, [&](std::size_t index) {
        const auto basin = unsigned(index);

        // Empty basins make no volumes.
        if (basins[basin].empty()) {
            return;
        }

        splitter.fit(basin, basins[basin], fitted[basin]);
    });

    add_fits(plan, fitted);
    plan.covered = covered_cells(field, plan);

    plan.uncovered = unsigned(field.cells.size()) - plan.covered;
    plan.volume_limit_exceeded = plan.volumes.size() > volume_limit;

    return plan;
}

std::vector<float> spatial_reflection_coverage_tops(
    const BakeScene& geometry, const SpatialWatershed& field, float outdoor_height, float ray_bias
) {
    const Scene scene(geometry);
    return spatial_reflection_coverage_tops(scene, field, outdoor_height, ray_bias, {1});
}

std::vector<float> spatial_reflection_coverage_tops(
    const Scene& scene,
    const SpatialWatershed& field,
    float outdoor_height,
    float ray_bias,
    const BakeExecution& execution
) {
    // The height and the bias must be finite and positive.
    if (!std::isfinite(outdoor_height) || outdoor_height <= 0 || !std::isfinite(ray_bias)
        || ray_bias <= 0) {
        throw std::runtime_error("invalid reflection coverage query");
    }

    float maximum_z = -INFINITY;

    // Find the highest vertex.
    for (const auto& triangle : scene.input.triangles) {
        // Each corner.
        for (const auto& p : triangle.vertices) {
            maximum_z = std::max(maximum_z, p[2]);
        }
    }

    std::vector<float> tops(field.spans.size());

    // Find each span's top.
    parallel_bake_indices(field.spans.size(), execution, [&](std::size_t i) {
        const auto& span = field.spans[i];
        if (span.underwater) {
            tops[i] = span.top;
            return;
        }
        const float floor = span.height(span.floor);
        const float start_height = floor + std::max(.05f, ray_bias * 2);
        const auto start = span.point(start_height);
        // Search beyond the analysis cap to avoid treating tall rooms as sky.
        const float far = span.up == Float3{0, 0, 1}
                              ? std::max(outdoor_height, maximum_z - start[2] + 1)
                              : outdoor_height;
        const auto roof = scene.trace(start, span.up, ray_bias, far);

        const float open_top = roof.hit.geomID != RTC_INVALID_GEOMETRY_ID
                                   ? start_height + roof.ray.tfar
                                   : floor + outdoor_height;

        tops[i] = open_top;
        scene.check_error();
    });

    return tops;
}

void extend_spatial_reflection_coverage(
    const SpatialWatershed& field,
    SpatialVolumePlan& plan,
    std::span<const float> span_tops,
    const BakeExecution& execution
) {
    // Reflection plans grow to their span tops.
    if (plan.settings.kind == SpatialVolumeKind::Reflection) {
        extend_spatial_reflection_coverage(SpatialVolumeFitData(field), plan, span_tops, execution);
    }
}

namespace {
// Grows one reflection box towards its span tops, within a bounded take of outside cells.
struct BoxGrowth {
    // Finds the targets and outside cells of `original`.
    BoxGrowth(
        const SpatialWatershed& field,
        const SpatialVolumeFitSettings& settings,
        const SpatialFittedVolume& original,
        std::span<const float> span_tops
    )
        : field(field),
          settings(settings),
          original(original),
          allowance(unsigned(original.cells.size() / 20)) {
        find_outside(find_targets(span_tops));
    }

    // True when `p` is inside `v`.
    static bool contains(const SpatialFittedVolume& v, Float3 p) {
        p = v.frame.to_local(add(p, mul(v.origin, -1)));
        return p[0] >= -.001f && p[1] >= -.001f && p[2] >= -.001f && p[0] <= v.extent[0] + .001f
               && p[1] <= v.extent[1] + .001f && p[2] <= v.extent[2] + .001f;
    }

    // The box grown by `fraction` of the way over each target.
    [[nodiscard]] SpatialFittedVolume candidate(float fraction) const {
        auto v = original;
        Float3 lo{};
        Float3 hi = original.extent;

        // Grow the box over each target.
        for (auto p : targets) {
            // Grow in world Z, then project into the existing fitted frame.
            // Do not stretch local Z on tilted pipes and sloping rooms.
            auto q = original.frame.to_local(add(p, mul(original.origin, -1)));

            // Per axis.
            for (unsigned k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], (q[k] - settings.padding) * fraction);
                hi[k] = std::max(
                    hi[k],
                    original.extent[k] + (q[k] + settings.padding - original.extent[k]) * fraction
                );
            }
        }

        v.origin = add(original.origin, original.frame.to_world(lo));
        v.extent = add(hi, mul(lo, -1));

        return v;
    }

    // Bound newly engulfed receiver support, including other parts of this basin. Existing blend
    // overlaps do not consume the growth allowance.
    [[nodiscard]] bool acceptable(const SpatialFittedVolume& v) const {
        // Each axis stays within the limit.
        for (unsigned k = 0; k < 3; ++k) {
            // Too long fails.
            if (v.extent[k] > std::max(original.extent[k], settings.maximum_extent) + .001f) {
                return false;
            }
        }

        unsigned extra = 0;

        // Count the outside cells it takes in.
        for (auto i : outside) {
            // Too many fails.
            if (contains(v, field.cells[i].position) && ++extra > allowance) {
                return false;
            }
        }

        return true;
    }

    // Returns the grown box, and its growth in `growth`.
    [[nodiscard]] SpatialFittedVolume grow(float& growth) const {
        auto expanded = candidate(growth);

        // Shrink the growth when the full one fails.
        if (!acceptable(expanded)) {
            float lo = 0;
            float hi = 1;

            // Bisect fourteen times.
            for (unsigned iteration = 0; iteration < 14; ++iteration) {
                const float mid = (lo + hi) * .5f;

                // Keep the larger working size.
                if (acceptable(candidate(mid))) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }

            growth = lo;
            expanded = candidate(growth);
        }

        return expanded;
    }

    const SpatialWatershed& field;             // The cells.
    const SpatialVolumeFitSettings& settings;  // Padding and limits.
    const SpatialFittedVolume& original;       // The box before growth.
    unsigned allowance;                        // Outside cells it may take in.
    std::vector<Float3> targets;               // Points to grow over.
    std::vector<unsigned> outside;             // Cells outside the box and not its own.

private:
    // Lists the targets and returns the box's own cells.
    std::vector<bool> find_targets(std::span<const float> span_tops) {
        std::vector<bool> owned(field.cells.size());

        // Mark the box's cells.
        for (auto i : original.cells) {
            owned[i] = true;
            const auto& c = field.cells[i];
            const auto& s = field.spans[c.span];
            // Only the part owning a column's highest band grows upward. Lower
            // stacked parts must not expand through the part above them.
            const float band = (s.top - s.bottom) / std::max(1.f, std::ceil(s.top - s.bottom));

            // Dry cells near the top of their span are targets.
            const float height = s.height(c.position);
            if (!s.underwater && height >= s.top - band) {
                targets.push_back(s.point(std::max(height, span_tops[c.span])));
            }
        }

        return owned;
    }

    // List the cells outside the box and not its own.
    void find_outside(const std::vector<bool>& owned) {
        // Each cell.
        for (unsigned i = 0; i < field.cells.size(); ++i) {
            // Only those.
            if (!owned[i] && !contains(original, field.cells[i].position)) {
                outside.push_back(i);
            }
        }
    }
};
}  // namespace

void extend_spatial_reflection_coverage(
    const SpatialVolumeFitData& data,
    SpatialVolumePlan& plan,
    std::span<const float> span_tops,
    const BakeExecution& execution
) {
    const auto& field = data.field();

    // Only reflection plans grow.
    if (plan.settings.kind != SpatialVolumeKind::Reflection) {
        return;
    }

    // One finite top per span.
    if (span_tops.size() != field.spans.size()
        || std::any_of(span_tops.begin(), span_tops.end(), [](float z) {
               return !std::isfinite(z);
           })) {
        throw std::runtime_error("invalid reflection coverage heights");
    }

    Fitter fitter(data, plan.settings);

    parallel_bake_indices(plan.volumes.size(), execution, [&](std::size_t index) {
        auto& box = plan.volumes[index];
        const BoxGrowth search(field, plan.settings, box, span_tops);
        float growth = 1;
        auto expanded = search.grow(growth);

        box = std::move(expanded);
        box.coverage_growth = growth;
        box.volume = product(box.extent);
        box.score = box.volume / product(plan.settings.spacing) + plan.settings.volume_cost;
        box.foreign_volume = box.occupied_volume = 0;
        fitter.measure(box);
    });
    plan.fitted_volume = 0;

    // Sum the fitted volume.
    for (const auto& box : plan.volumes) {
        plan.fitted_volume += box.volume;
    }
}
}  // namespace openrac::lighting::bake_detail
