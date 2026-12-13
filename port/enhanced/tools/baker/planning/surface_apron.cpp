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

// Appends to `directions` the unit directions from a cube's centre to its neighbours in layer `z`
// (-1, 0 or 1).
void cube_layer_directions(int z, std::vector<Float3>& directions) {
    // Each row.
    for (const int y : {-1, 0, 1}) {
        // Each column.
        for (const int x : {-1, 0, 1}) {
            // All but the centre.
            if (x || y || z) {
                directions.push_back(unit({float(x), float(y), float(z)}));
            }
        }
    }
}

// Sample rendered surfaces visible from playable space, including walls below ledges.
std::vector<Float3> visible_surfaces(
    const BakeScene& source, std::span<const EnvironmentFloorSample> floors, unsigned threads
) {
    const Scene scene(source, {}, {.threads = threads, .prepare_emission_averages = false});
    std::vector<Float3> directions;

    // The 26 directions to the neighbours of a cube.
    for (const int z : {-1, 0, 1}) {
        cube_layer_directions(z, directions);
    }

    std::set<Float3> visited;
    std::vector<Float3> result;

    // Look around from each floor.
    for (const auto& floor : floors) {
        const auto eye = add(floor.position, {0, 0, 1.25f});

        // Along each direction.
        for (const auto direction : directions) {
            const auto hit = scene.trace(eye, direction, .01f, 24);

            // A miss sees no surface.
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                continue;
            }

            const auto point = add(eye, mul(direction, hit.ray.tfar));
            const Float3 cell{std::floor(point[0]), std::floor(point[1]), std::floor(point[2])};

            // Keep one point per unit cell.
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

    // Divide by the spacing per axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        coordinate[axis] /= grid.spacing[axis];
    }

    return coordinate;
}

// Match the shader's one-cell ramp, including the two-cell upper Z fade.
float boundary(const ProbeGrid& grid, Float3 coordinate, unsigned faces = 0) {
    float edge = 1;

    // The nearest distance to any face, counting padded faces.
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

// Inserts `candidate` into `strongest`, kept sorted by falling score; the weakest drops out.
void insert_strongest(std::array<Influence, kDenseProbeSlots>& strongest, Influence candidate) {
    // Insert into the sorted slots.
    for (auto& slot : strongest) {
        // A higher score moves the slot down.
        if (candidate.score > slot.score) {
            std::swap(candidate, slot);
        }
    }
}

// Use the same three strongest volumes as the runtime, assuming valid bake support.
std::vector<std::vector<Receiver>> edge_receivers(
    std::span<const Float3> points, std::span<const DenseSurfaceGrid> grids
) {
    std::vector<std::vector<Receiver>> result(grids.size());

    // Find the strongest grids at each surface point.
    for (const auto point : points) {
        std::array<Influence, kDenseProbeSlots> strongest{};

        // Each grid's weight and score at the point.
        for (std::size_t i = 0; i < grids.size(); ++i) {
            const auto& grid = grids[i].grid;
            const float weight = boundary(grid, grid_coordinate(grid, point));
            const float score = weight / (grid.spacing[0] * grid.spacing[1] * grid.spacing[2]);

            insert_strongest(strongest, {i, weight, score});
        }

        const auto best = strongest.front();
        float other = 0;

        // Sum the weight of the other grids.
        for (std::size_t slot = 1; slot < strongest.size(); ++slot) {
            other += strongest[slot].weight;
        }

        // Too little weight in an automatic grid makes a receiver for it.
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

    // Shift the origin and add probes per padded face.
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

    // Try each set of faces to pad.
    for (unsigned faces = 1; faces < kFaceMasks; ++faces) {
        const auto probes = padded_grid(grid, faces).probe_count();

        // Sets over the probe budget are skipped.
        if (probes > maximum_probes) {
            continue;
        }

        float gain = 0;
        unsigned improved = 0;

        // Count the receivers the padding helps.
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

    // Without floors or automatic grids nothing grows.
    if (floors.empty() || std::ranges::none_of(grids, &DenseSurfaceGrid::automatic)) {
        return {};
    }

    const auto points = visible_surfaces(scene, floors, threads);
    const auto receivers = edge_receivers(points, grids);
    DenseSurfaceGrowth growth;

    // Pad each grid that has receivers.
    for (std::size_t i = 0; i < grids.size(); ++i) {
        // One receiver is not enough.
        if (receivers[i].size() < 2) {
            continue;
        }

        auto& grid = grids[i].grid;
        const auto faces = best_padding(grid, receivers[i], maximum_probes);

        // Pad the grid when a set helps.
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
