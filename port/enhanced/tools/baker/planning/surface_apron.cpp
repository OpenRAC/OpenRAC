// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Extend automatic grids to keep visible surfaces inside their dense blend band.
#include "enhanced/tools/baker/planning/surface_apron.h"

#include <cmath>
#include <set>

#include "common/profiler.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/probe_regions.h"

namespace openrac::lighting {
namespace {
using namespace bake_detail;

constexpr float kTargetDenseWeight = .9f;
constexpr unsigned kFaceMasks = 1u << 6;

// Sample rendered surfaces visible from playable space, including walls below ledges.
std::vector<Float3> visible_surfaces(
    const BakeScene& source, std::span<const EnvironmentFloorSample> floors, unsigned threads
) {
    Scene scene(source, {}, {.threads = threads, .prepare_emission_averages = false});
    std::vector<Float3> directions;

    for (int z : {-1, 0, 1}) {
        for (int y : {-1, 0, 1}) {
            for (int x : {-1, 0, 1}) {
                if (x || y || z) {
                    directions.push_back(unit({float(x), float(y), float(z)}));
                }
            }
        }
    }

    std::set<Float3> visited;
    std::vector<Float3> result;

    for (const auto& floor : floors) {
        const auto eye = add(floor.position, {0, 0, 1.25f});

        for (const auto direction : directions) {
            const auto hit = scene.trace(eye, direction, .01f, 24);

            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                continue;
            }

            const auto point = add(eye, mul(direction, hit.ray.tfar));
            const Float3 cell{std::floor(point[0]), std::floor(point[1]), std::floor(point[2])};

            if (visited.insert(cell).second) {
                result.push_back(point);
            }
        }
    }

    scene.check_error();

    return result;
}

Float3 grid_coordinate(const ProbeGrid& grid, Float3 point) {
    auto coordinate = grid.frame.to_local(add(point, mul(grid.origin, -1)));

    for (unsigned axis = 0; axis < 3; ++axis) {
        coordinate[axis] /= grid.spacing[axis];
    }

    return coordinate;
}

// Match the shader's one-cell ramp, including the two-cell upper Z fade.
float boundary(const ProbeGrid& grid, Float3 coordinate, unsigned faces = 0) {
    float edge = 1;

    for (unsigned axis = 0; axis < 3; ++axis) {
        const float lower = coordinate[axis] + float((faces >> (2 * axis)) & 1u);

        const float upper = float(grid.dimensions[axis] - 1) - coordinate[axis]
                            + float((faces >> (2 * axis + 1)) & 1u);
        edge = std::min({edge, lower, upper * (axis == 2 ? .5f : 1.f)});
    }

    edge = std::max(0.f, edge);

    return edge * edge * (3.f - 2.f * edge);
}

struct Receiver {
    Float3 coordinate;
    float other_weight;
    float weight;
};

struct Influence {
    std::size_t index = 0;
    float weight = 0;
    float score = 0;
};

// Use the same three strongest volumes as the runtime, assuming valid bake support.
std::vector<std::vector<Receiver>> edge_receivers(
    std::span<const Float3> points, std::span<const DenseSurfaceGrid> grids
) {
    std::vector<std::vector<Receiver>> result(grids.size());

    for (const auto point : points) {
        std::array<Influence, kDenseProbeSlots> strongest{};

        for (std::size_t i = 0; i < grids.size(); ++i) {
            const auto& grid = grids[i].grid;
            const float weight = boundary(grid, grid_coordinate(grid, point));
            const float score = weight / (grid.spacing[0] * grid.spacing[1] * grid.spacing[2]);
            Influence candidate{i, weight, score};

            for (auto& slot : strongest) {
                if (candidate.score > slot.score) {
                    std::swap(candidate, slot);
                }
            }
        }

        const auto best = strongest.front();
        float other = 0;

        for (std::size_t slot = 1; slot < strongest.size(); ++slot) {
            other += strongest[slot].weight;
        }

        if (best.weight > 0 && best.weight + other < kTargetDenseWeight
            && grids[best.index].automatic) {
            result[best.index].push_back(
                {grid_coordinate(grids[best.index].grid, point), other, best.weight}
            );
        }
    }

    return result;
}

ProbeGrid padded_grid(ProbeGrid grid, unsigned faces) {
    Float3 shift{};

    for (unsigned axis = 0; axis < 3; ++axis) {
        const unsigned lower = (faces >> (2 * axis)) & 1u;
        const unsigned upper = (faces >> (2 * axis + 1)) & 1u;

        shift[axis] = -float(lower) * grid.spacing[axis];
        grid.dimensions[axis] += lower + upper;
    }

    grid.origin = add(grid.origin, grid.frame.to_world(shift));

    return grid;
}

// Try face combinations together so a corner receiver can justify growing both edges.
unsigned best_padding(
    const ProbeGrid& grid, std::span<const Receiver> receivers, std::size_t maximum_probes
) {
    unsigned best = 0;
    float best_gain = 0;
    std::size_t best_probes = grid.probe_count();

    for (unsigned faces = 1; faces < kFaceMasks; ++faces) {
        const auto probes = padded_grid(grid, faces).probe_count();

        if (probes > maximum_probes) {
            continue;
        }

        float gain = 0;
        unsigned improved = 0;

        for (const auto& receiver : receivers) {
            const float weight = boundary(grid, receiver.coordinate, faces);

            const float change =
                std::min(kTargetDenseWeight - receiver.other_weight, weight) - receiver.weight;
            gain += change;
            improved += change >= .05f;
        }

        // Require evidence from distinct surface cells and count only useful coverage gains.
        if (improved >= 2 && (gain > best_gain || (gain == best_gain && probes < best_probes))) {
            best = faces;
            best_gain = gain;
            best_probes = probes;
        }
    }

    return best;
}
}  // namespace

DenseSurfaceGrowth extend_dense_surface_coverage(
    const BakeScene& scene,
    std::span<const EnvironmentFloorSample> floors,
    std::span<const DenseSurfaceGrid> grids,
    std::size_t maximum_probes,
    unsigned threads
) {
    const profiling::Zone timing("Fit dense probe grids to visible surfaces");

    if (floors.empty() || std::ranges::none_of(grids, &DenseSurfaceGrid::automatic)) {
        return {};
    }

    const auto points = visible_surfaces(scene, floors, threads);
    const auto receivers = edge_receivers(points, grids);
    DenseSurfaceGrowth growth;

    for (std::size_t i = 0; i < grids.size(); ++i) {
        if (receivers[i].size() < 2) {
            continue;
        }

        auto& grid = grids[i].grid;
        const auto faces = best_padding(grid, receivers[i], maximum_probes);

        if (faces) {
            const auto previous = grid.probe_count();

            grid = padded_grid(grid, faces);
            ++growth.grids;
            growth.probes += grid.probe_count() - previous;
        }
    }

    return growth;
}

}  // namespace openrac::lighting
