// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Gameplay surfaces derived from authored swimmable collision, independently of water rendering.

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <unordered_map>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/environment_bake.h"
#include "polaris/enhanced/lighting/environment_water_internal.h"

namespace openrac::lighting {
namespace {
using Key = std::array<int, 3>;
constexpr unsigned kMaximumWaterCells =
    32768;  // Bound planning memory before creating either medium.

// Winding-independent vertical intersection with a nondegenerate collision triangle.
std::optional<float> height(const GameplayTriangle& t, Float2 p) {
    const auto& a = t.vertices[0];
    const auto& b = t.vertices[1];
    const auto& c = t.vertices[2];
    const float determinant = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);

    // A degenerate triangle has no height.
    if (std::abs(determinant) < .0001f) {
        return {};
    }

    const float u = ((b[1] - c[1]) * (p[0] - c[0]) + (c[0] - b[0]) * (p[1] - c[1])) / determinant;
    const float v = ((c[1] - a[1]) * (p[0] - c[0]) + (a[0] - c[0]) * (p[1] - c[1])) / determinant;

    // Points outside the triangle have no height.
    if (u < -.0001f || v < -.0001f || u + v > 1.0001f) {
        return {};
    }

    return u * a[2] + v * b[2] + (1 - u - v) * c[2];
}

// XY buckets over collision triangles: a vertical line through p can only meet the triangles
// listed under p's bucket. Candidates come in increasing index order, as a full scan visits them.
class Columns {
public:
    explicit Columns(std::span<const GameplayTriangle> triangles) : m_triangles(triangles) {
        // Bucket each triangle.
        for (unsigned i = 0; i < triangles.size(); ++i) {
            const auto& v = triangles[i].vertices;
            float low[2] = {v[0][0], v[0][1]};
            float high[2] = {v[0][0], v[0][1]};

            // Its XY bounds.
            for (const auto& p : v) {
                // Per axis.
                for (unsigned axis = 0; axis < 2; ++axis) {
                    low[axis] = std::min(low[axis], p[axis]);
                    high[axis] = std::max(high[axis], p[axis]);
                }
            }

            // height() accepts points a little outside the triangle (barycentric slack).
            const float margin = .001f * std::max(high[0] - low[0], high[1] - low[1]) + .001f;
            const int x0 = cell(low[0] - margin);
            const int x1 = cell(high[0] + margin);
            const int y0 = cell(low[1] - margin);
            const int y1 = cell(high[1] + margin);

            // Wide or bad triangles go in their own list.
            if (!std::isfinite(low[0] + low[1] + high[0] + high[1])
                || std::int64_t{x1 - x0 + 1} * (y1 - y0 + 1) > 1024) {
                m_wide.push_back(i);
                continue;
            }

            // Each bucket on X.
            for (int x = x0; x <= x1; ++x) {
                // And on Y.
                for (int y = y0; y <= y1; ++y) {
                    m_buckets[key(x, y)].push_back(i);
                }
            }
        }
    }

    // Calls visit(triangle) for each candidate under p in index order until visit returns true.
    template <class Visit>
    void each(Float2 p, const Visit& visit) const {
        static const std::vector<unsigned> nothing;
        const auto found = m_buckets.find(key(cell(p[0]), cell(p[1])));
        const auto& local = found == m_buckets.end() ? nothing : found->second;
        auto a = local.begin();
        auto b = m_wide.begin();

        // Merge both lists in index order.
        while (a != local.end() || b != m_wide.end()) {
            const bool take_local = b == m_wide.end() || (a != local.end() && *a < *b);
            const auto index = take_local ? *a++ : *b++;

            // Stop when the visitor is done.
            if (visit(m_triangles[index])) {
                return;
            }
        }
    }

private:
    static constexpr float kCell = 8;

    static int cell(float value) {
        return static_cast<int>(std::floor(std::clamp(value / kCell, -1.e8f, 1.e8f)));
    }

    static std::uint64_t key(int x, int y) {
        return (std::uint64_t{static_cast<std::uint32_t>(x)} << 32) | static_cast<std::uint32_t>(y);
    }

    std::span<const GameplayTriangle> m_triangles;
    std::unordered_map<std::uint64_t, std::vector<unsigned>> m_buckets;
    std::vector<unsigned> m_wide;  // too large to bucket; merged into every query
};

// Adds the water cell at grid point `x`, `y`, at `p` and height `z`; cells are capped at 32768.
void add_water_cell(std::map<Key, Float3>& result, int x, int y, Float2 p, float z) {
    result[{x, y, int(std::round(z * 4))}] = {p[0], p[1], z};

    // Cells are capped at 32768.
    if (result.size() > kMaximumWaterCells) {
        throw std::runtime_error("swimming gameplay surface exceeds 32768 cells");
    }
}

// Adds the grid points of swimmable triangle `t` to `result`, unless `t` is too steep.
void add_triangle_cells(std::map<Key, Float3>& result, const GameplayTriangle& t, float spacing) {
    Float3 low = t.vertices[0];
    Float3 high = low;

    // Its bounds.
    for (auto p : t.vertices) {
        // Per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], p[axis]);
            high[axis] = std::max(high[axis], p[axis]);
        }
    }

    const auto normal = bake_detail::cross(
        bake_detail::add(t.vertices[1], bake_detail::mul(t.vertices[0], -1)),
        bake_detail::add(t.vertices[2], bake_detail::mul(t.vertices[0], -1))
    );

    // Test slope, not total height change: broad, gently sloping water triangles
    // otherwise leave artificial dry gaps while equally sloped small triangles survive.
    if (std::abs(normal[2]) < .98f * std::sqrt(bake_detail::dot(normal, normal))) {
        return;
    }

    // Each grid point on X.
    for (int x = int(std::ceil(low[0] / spacing)); x <= int(std::floor(high[0] / spacing)); ++x) {
        // And on Y.
        for (int y = int(std::ceil(low[1] / spacing)); y <= int(std::floor(high[1] / spacing));
             ++y) {
            const Float2 p{float(x) * spacing, float(y) * spacing};

            // Points on the triangle add a cell.
            if (const auto z = height(t, p)) {
                add_water_cell(result, x, y, p, *z);
            }
        }
    }
}

// Only nearly horizontal authored collision faces define a swimming plane; waterfalls do not.
std::map<Key, Float3> water_cells(std::span<const GameplayTriangle> triangles, float spacing) {
    std::map<Key, Float3> result;

    // Sample each swimmable triangle.
    for (const auto& t : triangles) {
        // Others are skipped.
        if (!t.swimmable) {
            continue;
        }

        add_triangle_cells(result, t, spacing);
    }

    return result;
}

// A nearby reachable bank anchors the whole connected swimming surface, not unrelated background water.
unsigned bank(std::span<const EnvironmentFloorSample> floors, Float3 p) {
    unsigned result = ~0u;
    float best = 24 * 24;  // Gameplay-scale shoreline search, not a whole-level proximity test.

    // Find the nearest bank floor.
    for (unsigned i = 0; i < floors.size(); ++i) {
        const auto& q = floors[i].position;
        const float distance = (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]);

        // Near, and between half a unit below and four above.
        if (distance < best && q[2] >= p[2] - .5f && q[2] <= p[2] + 4) {
            best = distance;
            result = i;
        }
    }

    return result;
}

// Find the nearest actual basin floor; missing bathymetry must not invent underwater receivers.
std::optional<float> bottom(const Columns& triangles, Float3 p) {
    std::optional<float> result;

    triangles.each({p[0], p[1]}, [&](const GameplayTriangle& t) {
        // Only solid triangles.
        if (t.swimmable) {
            return false;
        }

        const auto z = height(t, {p[0], p[1]});

        // The highest floor below the point, within 64 units.
        if (z && *z < p[2] - .1f && *z >= p[2] - 64 && (!result || *z > *result)) {
            result = z;
        }

        return false;
    });

    return result;
}

// One authored water sample and its nearest solid basin floor, when collision provides one.
struct WaterPoint {
    Float3 surface{};
    std::optional<float> bottom;
};

// Sampling policy shared by both sides of a swimming waterline.
struct WaterGrid {
    float spacing = 2;
    float minimum_swim_depth = 1;
};

// Creates one floating or submerged receiver, leaving shallow water to the walking-floor path.
std::optional<EnvironmentFloorSample> swimming_sample(
    const WaterPoint& point, const EnvironmentFloorSample& shore, WaterGrid grid, bool underwater
) {
    auto p = point.surface;
    const float water = p[2];

    // Shallow water is traversed on its bed, without a second reflection medium.
    if (point.bottom && water - *point.bottom < grid.minimum_swim_depth) {
        return {};
    }

    // Underwater samples need a known bed.
    if (underwater) {
        // Unknown bathymetry permits swimming at the surface, but cannot invent a basin floor.
        if (!point.bottom) {
            return {};
        }

        p[2] = *point.bottom;
    }

    EnvironmentFloorSample sample;

    sample.position = p;
    sample.anchor = true;
    sample.sky = underwater ? 0.f : shore.sky;
    sample.lighting_labels = shore.lighting_labels;
    sample.water_height = water;
    sample.water_bottom = point.bottom;
    // Both layers are swimming domains, not walking-floor fragments.
    sample.swimming_surface = true;
    sample.underwater = underwater;
    sample.height_bounds = Float2{p[2] - .8f, underwater ? water - .25f : water + 3.8f};

    return sample;
}

// Appends one pool's swimming grids to the floors.
struct PoolGrids {
    std::span<const WaterPoint> points;           // The pool's water points.
    const EnvironmentFloorSample& shore;          // Its shore floor, for metadata.
    unsigned& region;                             // Next free region.
    WaterGrid grid;                               // Sampling policy.
    std::vector<EnvironmentFloorSample>& floors;  // Floors to append to.

    // Appends the samples of one medium; returns each one's grid cell.
    std::map<std::array<int, 2>, unsigned> append_samples(bool underwater) {
        std::map<std::array<int, 2>, unsigned> cells;

        // Make a sample for each point.
        for (const auto& point : points) {
            auto sample = swimming_sample(point, shore, grid, underwater);

            // One grid contains only receivers that belong to its swimming medium.
            if (!sample) {
                continue;
            }

            const auto p = sample->position;

            // Underwater samples near an existing floor are skipped.
            if (underwater && std::any_of(floors.begin(), floors.end(), [&](const auto& floor) {
                    const float dx = floor.position[0] - p[0];
                    const float dy = floor.position[1] - p[1];
                    return !floor.swimming_surface
                           && dx * dx + dy * dy <= .25f * grid.spacing * grid.spacing
                           && std::abs(floor.position[2] - p[2]) <= .5f * grid.spacing;
                })) {
                continue;  // Existing solid-floor samples already represent this basin bed.
            }

            sample->region = region;
            cells[{int(std::round(p[0] / grid.spacing)), int(std::round(p[1] / grid.spacing))}] =
                unsigned(floors.size());
            floors.push_back(std::move(*sample));
        }

        return cells;
    }

    // Link each cell to its right and upper neighbours.
    void link(const std::map<std::array<int, 2>, unsigned>& cells, bool underwater) {
        // Each cell.
        for (const auto& [cell, id] : cells) {
            // Each direction.
            for (auto shift : {std::array<int, 2>{1, 0}, std::array<int, 2>{0, 1}}) {
                const auto found = cells.find({cell[0] + shift[0], cell[1] + shift[1]});

                // Underwater cells always link; surface cells within two units of height.
                if (found != cells.end()
                    && (underwater
                        || std::abs(floors[id].position[2] - floors[found->second].position[2])
                               <= 2)) {
                    floors[id].neighbours.push_back(found->second);
                    floors[found->second].neighbours.push_back(id);
                }
            }
        }
    }
};

// Top and submerged grids keep distinct region identities and never share walking edges.
void append_pool(
    std::span<const WaterPoint> points,
    const EnvironmentFloorSample& shore,
    unsigned& region,
    WaterGrid grid,
    std::vector<EnvironmentFloorSample>& floors
) {
    // Surface and underwater samples.
    for (const bool underwater : {false, true}) {
        PoolGrids pool{points, shore, region, grid, floors};

        pool.link(pool.append_samples(underwater), underwater);

        ++region;
    }
}

// Wading receivers use real support and reconnect through the ordinary collision-checked floor pass.
void append_wading(
    std::span<const WaterPoint> points,
    const EnvironmentFloorSample& shore,
    unsigned& region,
    float minimum_swim_depth,
    std::vector<EnvironmentFloorSample>& floors
) {
    // Add wading floors.
    for (const auto& point : points) {
        // Only known shallow beds qualify; deep or unknown water keeps its swimming domain.
        if (!point.bottom || point.surface[2] - *point.bottom >= minimum_swim_depth) {
            continue;
        }

        EnvironmentFloorSample sample;

        sample.position = {point.surface[0], point.surface[1], *point.bottom};
        sample.region = region++;
        sample.anchor = true;
        sample.sky = shore.sky;
        sample.lighting_labels = shore.lighting_labels;
        // A wading floor shares air-side reflections with dry land, so it has no medium boundary.
        sample.height_bounds = Float2{sample.position[2] - .8f, sample.position[2] + 3.8f};
        floors.push_back(std::move(sample));
    }
}

// Marks `floor` underwater when swimmable triangle `t` lies deep enough above it, inside the wet
// mask, and its basin is not above it. Returns true when it did.
bool mark_underwater(
    const Columns& triangles,
    EnvironmentFloorSample& floor,
    const GameplayTriangle& t,
    const std::function<bool(Float3)>& wet_mask,
    float minimum_swim_depth
) {
    // Only swimmable triangles.
    if (!t.swimmable) {
        return false;
    }

    const auto z = height(t, {floor.position[0], floor.position[1]});

    // A floor deep enough below the water may be underwater.
    if (z && floor.position[2] <= *z - minimum_swim_depth) {
        // Outside the wet mask it is not.
        if (wet_mask && !wet_mask({floor.position[0], floor.position[1], *z})) {
            return false;
        }

        const auto basin = bottom(triangles, {floor.position[0], floor.position[1], *z});

        // It must not sit below the basin.
        if (!basin || floor.position[2] < *basin - .25f) {
            return false;  // A sealed room beneath a basin is not automatically underwater.
        }

        floor.water_height = z;
        floor.water_bottom = basin;
        floor.underwater = true;
        floor.height_bounds = Float2{floor.position[2] - .8f, *z - .25f};
        return true;
    }

    return false;
}

// Keep sealed rooms beneath a basin dry even when their XY footprints overlap water collision.
void classify_land(
    const Columns& triangles,
    std::vector<EnvironmentFloorSample>& floors,
    const std::function<bool(Float3)>& wet_mask,
    float minimum_swim_depth
) {
    // Classify existing reachable basin floors before attempting any spatial merges.
    for (auto& floor : floors) {
        triangles.each({floor.position[0], floor.position[1]}, [&](const GameplayTriangle& t) {
            return mark_underwater(triangles, floor, t, wet_mask, minimum_swim_depth);
        });
    }
}

struct Pool {
    std::vector<Float3> points;
    unsigned shore = ~0u;
};

// Small authored height differences must not turn one swimming surface into tiny pools: queues
// the neighbours of cell `key`, at `p`, at about the same waterline.
void queue_pool_neighbours(
    const std::map<Key, Float3>& cells, const Key& key, Float3 p, std::vector<Key>& pending
) {
    // Each neighbour.
    for (auto shift :
         {std::array<int, 2>{1, 0},
          std::array<int, 2>{-1, 0},
          std::array<int, 2>{0, 1},
          std::array<int, 2>{0, -1}}) {
        // Small authored height differences must not turn one swimming surface into tiny pools.
        for (int dz = -1; dz <= 1; ++dz) {
            const Key next{key[0] + shift[0], key[1] + shift[1], key[2] + dz};
            const auto neighbour = cells.find(next);

            // Same height within a quarter unit.
            if (neighbour != cells.end() && std::abs(neighbour->second[2] - p[2]) <= .25f) {
                pending.push_back(next);
            }
        }
    }
}

// Flood only adjacent cells at approximately the same waterline.
Pool take_pool(std::map<Key, Float3>& cells, std::span<const EnvironmentFloorSample> land) {
    std::vector<Key> pending{cells.begin()->first};
    std::vector<Float3> pool;
    unsigned shore = ~0u;

    // Flood the pool.
    for (unsigned i = 0; i < pending.size(); ++i) {
        const auto key = pending[i];
        const auto found = cells.find(key);

        // Taken cells are skipped.
        if (found == cells.end()) {
            continue;
        }

        const auto p = found->second;

        cells.erase(found);
        pool.push_back(p);

        // Find the pool's shore once.
        if (shore == ~0u) {
            shore = bank(land, p);
        }

        queue_pool_neighbours(cells, key, p, pending);
    }

    return {std::move(pool), shore};
}

}  // namespace

// Throws unless `spacing` and `minimum_swim_depth` are in range.
void check_swimming_inputs(float spacing, float minimum_swim_depth) {
    // Spacing is from 0.5 to 8 units.
    if (!std::isfinite(spacing) || spacing < .5f || spacing > 8) {
        throw std::runtime_error("invalid swimming surface sample spacing");
    }

    // The threshold is a level policy, not a property of the water renderer or material.
    if (!std::isfinite(minimum_swim_depth) || minimum_swim_depth < .25f || minimum_swim_depth > 8) {
        throw std::runtime_error("invalid minimum swimming depth");
    }
}

// NOLINTNEXTLINE(readability-function-size): six inputs, a public API the baker and tests call
void append_swimming_surfaces(
    std::span<const GameplayTriangle> triangles,
    std::vector<EnvironmentFloorSample>& floors,
    float spacing,
    const std::function<bool(Float3)>& wet_mask,
    float minimum_swim_depth,
    const BakeTraversalSettings& traversal
) {
    check_swimming_inputs(spacing, minimum_swim_depth);

    auto cells = water_cells(triangles, spacing);

    // Keep only wet cells.
    if (wet_mask) {
        std::erase_if(cells, [&](const auto& cell) { return !wet_mask(cell.second); });
    }

    const auto land = floors;
    const auto original_count = unsigned(floors.size());
    unsigned region = 0;

    // Find the next free region.
    for (const auto& floor : floors) {
        region = std::max(region, floor.region + 1);
    }

    const Columns columns(triangles);

    classify_land(columns, floors, wet_mask, minimum_swim_depth);

    // Take pools until none are left.
    while (!cells.empty()) {
        const auto pool = take_pool(cells, land);

        {
            std::vector<WaterPoint> points;

            points.reserve(pool.points.size());

            // Reuse bathymetry across wading classification and both swimming layers.
            for (auto surface : pool.points) {
                points.push_back({surface, bottom(columns, surface)});
            }

            // Shore proximity supplies initial metadata only. Actual reachability below
            // requires a clear entry and connected swimming routes from gameplay anchors.
            const auto shore = pool.shore != ~0u ? land[pool.shore] : EnvironmentFloorSample{};
            append_wading(points, shore, region, minimum_swim_depth, floors);
            append_pool(points, shore, region, {spacing, minimum_swim_depth}, floors);
        }
    }

    bake_detail::connect_reachable_water(triangles, floors, original_count, spacing, traversal);
}
}  // namespace openrac::lighting
