// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reachability is shared by water receivers, basin floors, GI and reflection placement.

#include <algorithm>
#include <cmath>
#include <map>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/environment_water_internal.h"
#include "polaris/enhanced/lighting/room_distance_field.h"

namespace openrac::lighting::bake_detail {
namespace {
bool wet(const EnvironmentFloorSample& floor) {
    return floor.swimming_surface || floor.underwater;
}

// The floors water reachability works on, and the controls it uses.
struct WaterFloors {
    const Scene& scene;                           // Solid collision.
    std::vector<EnvironmentFloorSample>& floors;  // Every floor, the added ones last.
    unsigned original_count = 0;                  // Floors before the added water floors.
    float spacing = 0;                            // Floor spacing.
    const BakeSettings& settings;                 // Traversal limits.
};

// The water level a dry component borders.
struct WaterLevel {
    std::optional<float> water;  // Lowest neighbouring water height.
    float highest = 0;           // Highest neighbouring water height.
    bool consistent = true;      // True while the heights agree within a quarter unit.

    // Adds a neighbouring water height.
    void add(float height) {
        // The first sets it.
        if (!water) {
            highest = height;
        }

        highest = std::max(highest, height);
        water = water ? std::min(*water, height) : height;
        consistent &= highest - *water <= .25f;
    }
};

// A connected dry component and where it touches underwater floors.
struct DryComponent {
    std::vector<unsigned> component;               // Its floors.
    std::vector<std::array<unsigned, 2>> entries;  // Its floor and the underwater neighbour.
    WaterLevel level;                              // The water it borders.
};

// Floods the dry component of original floor `first`, marking `seen`.
DryComponent dry_component(const WaterFloors& in, unsigned first, std::vector<bool>& seen) {
    const auto& floors = in.floors;
    const auto original_count = in.original_count;
    DryComponent result{{first}, {}, {}};
    auto& component = result.component;

    seen[first] = true;

    // Flood the component.
    for (unsigned i = 0; i < component.size(); ++i) {
        // Each neighbour.
        for (auto b : floors[component[i]].neighbours) {
            // Added floors are skipped.
            if (b >= original_count) {
                continue;
            }

            const auto& water_height = floors[b].water_height;

            // Underwater neighbours give the water height.
            // Underwater neighbours give the water height.
            if (floors[b].underwater && water_height) {
                result.level.add(*water_height);
                result.entries.push_back({component[i], b});
            } else if (!wet(floors[b]) && !seen[b]) {
                seen[b] = true;
                component.push_back(b);
            }
        }
    }

    return result;
}

// True when every floor of `dry` is reached through clear supported paths from its entries.
bool reaches_whole_component(const WaterFloors& in, const DryComponent& dry) {
    const auto& scene = in.scene;
    const auto& floors = in.floors;
    const auto original_count = in.original_count;
    const auto& settings = in.settings;
    const auto& component = dry.component;
    const auto& entries = dry.entries;

    const auto clear = [&](unsigned a, unsigned b) {
        return room_supported_path_clear(scene, floors[a].position, floors[b].position, settings)
               && room_supported_path_clear(
                   scene, floors[b].position, floors[a].position, settings
               );
    };
    std::vector<bool> reached(original_count);
    std::vector<unsigned> pending;

    // Start from the clear entries.
    for (auto entry : entries) {
        // Each once.
        if (!reached[entry[0]] && clear(entry[0], entry[1])) {
            reached[entry[0]] = true;
            pending.push_back(entry[0]);
        }
    }

    // Flood through clear dry floors.
    for (unsigned i = 0; i < pending.size(); ++i) {
        // Each neighbour.
        for (auto b : floors[pending[i]].neighbours) {
            // Original, dry, new and clear.
            if (b < original_count && !wet(floors[b]) && !reached[b] && clear(pending[i], b)) {
                reached[b] = true;
                pending.push_back(b);
            }
        }
    }

    // Every floor must be reached.
    return std::all_of(component.begin(), component.end(), [&](auto a) { return reached[a]; });
}

// Surface meshes describe the visible waterline, which can stop at an overhang.
// Recover small basin-floor slivers from adjacent confirmed water, not XY overlap.
void fill_underwater_floor_gaps(const WaterFloors& in) {
    auto& floors = in.floors;
    const auto original_count = in.original_count;
    const auto spacing = in.spacing;
    const auto& settings = in.settings;

    std::vector<bool> seen(original_count);

    // Check each dry component.
    for (unsigned first = 0; first < original_count; ++first) {
        // Seen and wet floors are skipped.
        if (seen[first] || wet(floors[first])) {
            continue;
        }

        const auto dry = dry_component(in, first, seen);
        const auto& component = dry.component;
        const auto water = dry.level.water;
        const auto consistent = dry.level.consistent;

        // Only small components under one consistent water level.
        if (!water || !consistent
            || static_cast<float>(component.size()) * spacing * spacing > 64) {
            continue;
        }

        // Components too close to the surface are skipped.
        if (std::any_of(component.begin(), component.end(), [&](auto a) {
                return floors[a].position[2] > *water - settings.traversal.minimum_swim_depth;
            })) {
            continue;
        }

        // Every floor must be reached.
        if (!reaches_whole_component(in, dry)) {
            continue;
        }

        // Mark each floor underwater.
        for (auto a : component) {
            auto& floor = floors[a];

            floor.underwater = true;
            floor.water_height = water;
            floor.water_bottom = floor.position[2];
            floor.height_bounds = Float2{floor.position[2] - .8f, *water - .25f};
        }
    }
}

struct WaterDomain {
    using Key = std::array<int, 2>;
    float spacing;
    std::map<Key, std::vector<float>> columns;

    [[nodiscard]] bool contains(Float3 p) const {
        const float x = p[0] / spacing;
        const float y = p[1] / spacing;

        // Each nearby column on X.
        for (int ix = int(std::ceil(x - .5001f)); ix <= int(std::floor(x + .5001f)); ++ix) {
            // And on Y.
            for (int iy = int(std::ceil(y - .5001f)); iy <= int(std::floor(y + .5001f)); ++iy) {
                const auto found = columns.find({ix, iy});

                // A column with water near the point.
                if (found != columns.end()
                    && std::any_of(found->second.begin(), found->second.end(), [&](float z) {
                           return std::abs(z - p[2]) <= .5f;
                       })) {
                    return true;
                }
            }
        }

        return false;
    }

    // True when water points `p` and `q`, at their water heights, connect through a swimmable
    // path `radius` wide.
    [[nodiscard]] bool connects(Float3 p, Float3 q, float radius) const {
        const auto d = add(q, mul(p, -1));
        const float length = std::hypot(d[0], d[1]);

        const Float3 side =
            length > .001f ? Float3{-d[1] / length, d[0] / length, 0} : Float3{1, 0, 0};
        const unsigned steps = std::max(1u, unsigned(std::ceil(length / .5f)));

        // Walk the line in steps.
        for (unsigned i = 0; i <= steps; ++i) {
            const auto point = add(p, mul(d, float(i) / float(steps)));

            // Across the body's width.
            for (const float offset : {-radius, 0.f, radius}) {
                // A point outside the water fails.
                if (!contains(add(point, mul(side, offset)))) {
                    return false;
                }
            }
        }

        return true;
    }
};

// Enter through a real shoreline, not a nearby roof or a sealed room below a pool: true when
// the walk from `land` to `water` stays in the water or on floors.
bool shoreline_clear(
    const Scene& scene,
    const EnvironmentFloorSample& water,
    const EnvironmentFloorSample& land,
    const BakeSettings& settings,
    const WaterDomain& domain
) {
    // Only surface water, with land near its waterline.
    if (water.underwater || !water.water_height || land.position[2] < *water.water_height - .5f
        || land.position[2] > *water.water_height + 2.f) {
        return false;
    }

    const auto delta = add(water.position, mul(land.position, -1));

    const unsigned steps = std::max(1u, unsigned(std::ceil(std::hypot(delta[0], delta[1]) / .5f)));

    // Walk from the land to the water.
    for (unsigned i = 0; i <= steps; ++i) {
        const auto point = add(land.position, mul(delta, float(i) / float(steps)));

        // Points in the water need no floor.
        if (domain.contains({point[0], point[1], *water.water_height})) {
            continue;
        }

        const auto support = room_floor_position(scene, point, settings);

        // Points on land need a floor within 0.75 units.
        if (!support || std::abs((*support)[2] - point[2]) > .75f) {
            return false;
        }
    }

    return true;
}

// True when the body fits along `a` to `b`: the lower sweep at the swimmers' feet catches
// submerged banks and partitions, the upper sweep checks headroom.
bool body_path_clear(
    const Scene& scene,
    const EnvironmentFloorSample& a,
    const EnvironmentFloorSample& b,
    const BakeSettings& settings
) {
    auto feet_a = a.position;
    auto feet_b = b.position;
    const float submerged = settings.traversal.player_height * .25f;

    const auto immersion = [&](const EnvironmentFloorSample& floor) {
        return floor.water_bottom
                   ? std::min(
                         submerged, std::max(0.f, floor.position[2] - *floor.water_bottom - .06f)
                     )
                   : submerged;
    };

    // Surface swimmers have their feet below the surface.
    if (a.swimming_surface && !a.underwater) {
        feet_a[2] -= immersion(a);
    }

    // The same for the other floor.
    if (b.swimming_surface && !b.underwater) {
        feet_b[2] -= immersion(b);
    }

    // The lower sweep catches submerged banks and partitions; the upper sweep checks
    // headroom. Both include player radius and endpoint clearance in both directions.
    return room_body_path_clear(scene, feet_a, feet_b, settings, true)
           && room_body_path_clear(scene, a.position, b.position, settings, true);
}

// True when the player can travel between floors `a` and `b`, walking or swimming.
bool water_connection(
    const Scene& scene,
    const EnvironmentFloorSample& a,
    const EnvironmentFloorSample& b,
    const BakeSettings& settings,
    const WaterDomain& domain
) {
    // Two dry floors need room for the body.
    if (!wet(a) && !wet(b)) {
        return room_body_path_clear(scene, a.position, a.position, settings)
               && room_body_path_clear(scene, b.position, b.position, settings)
               && !room_floor_path(scene, a.position, b.position, settings).empty();
    }

    // Two wet floors need the same water and a swimmable path.
    if (wet(a) && wet(b)) {
        // Different water fails.
        if (!a.water_height || !b.water_height || std::abs(*a.water_height - *b.water_height) > .25f
            || !domain.connects(
                {a.position[0], a.position[1], *a.water_height},
                {b.position[0], b.position[1], *b.water_height},
                settings.traversal.player_radius
            )) {
            return false;
        }
    } else {
        const auto& water = wet(a) ? a : b;
        const auto& land = wet(a) ? b : a;

        // Enter through a real shoreline.
        if (!shoreline_clear(scene, water, land, settings, domain)) {
            return false;
        }
    }

    return body_path_clear(scene, a, b, settings);
}

// Returns the solid triangles of `triangles` as bake geometry.
BakeScene solid_geometry(std::span<const GameplayTriangle> triangles) {
    BakeScene geometry;

    // Non-swimmable triangles are solid.
    for (const auto& triangle : triangles) {
        // Copy them.
        if (!triangle.swimmable) {
            BakeTriangle solid;

            solid.vertices = triangle.vertices;
            geometry.triangles.push_back(solid);
        }
    }

    return geometry;
}

// Clears the anchors and links of the added floors and bins the added surface floors' heights.
WaterDomain prepare_added_floors(
    std::vector<EnvironmentFloorSample>& floors, unsigned original_count, float spacing
) {
    WaterDomain domain{spacing, {}};

    // Added floors are not anchors.
    for (unsigned a = original_count; a < floors.size(); ++a) {
        floors[a].anchor = false;
        floors[a].neighbours.clear();

        // Bin the surface floors.
        if (floors[a].swimming_surface && !floors[a].underwater) {
            const auto p = floors[a].position;

            domain.columns[{int(std::round(p[0] / spacing)), int(std::round(p[1] / spacing))}]
                .push_back(p[2]);
        }
    }

    return domain;
}

// Links added floors to nearby floors they can travel to, binned on XY so vertical water-column
// links are kept without comparing every floor to every pool.
class WaterLinker {
public:
    // Links within `in.spacing` times two through `domain`.
    WaterLinker(const WaterFloors& in, const WaterDomain& domain)
        : m_in(in),
          m_domain(domain),
          m_range(in.spacing * 2) {}

    // Links every floor to the earlier floors near it.
    void link_all() {
        auto& floors = m_in.floors;
        const float range = m_range;

        // Link floors to nearby ones.
        for (unsigned a = 0; a < floors.size(); ++a) {
            const auto p = floors[a].position;
            const Key cell{int(std::floor(p[0] / range)), int(std::floor(p[1] / range))};

            link_around(a, cell);
            m_bins[cell].push_back(a);
        }
    }

private:
    using Key = std::array<int, 2>;

    // Links floor `a` to the floors binned around `cell`.
    void link_around(unsigned a, Key cell) {
        // Each bin on X.
        for (int dx = -1; dx <= 1; ++dx) {
            // And on Y.
            for (int dy = -1; dy <= 1; ++dy) {
                const auto found = m_bins.find({cell[0] + dx, cell[1] + dy});

                // Empty bins are skipped.
                if (found == m_bins.end()) {
                    continue;
                }

                // Each floor of the bin.
                for (auto b : found->second) {
                    link(a, b);
                }
            }
        }
    }

    // Links floors `a` and `b` when one is added, they are near and they connect.
    void link(unsigned a, unsigned b) {
        auto& floors = m_in.floors;
        const auto p = floors[a].position;
        const float range = m_range;

        // Two original floors are already linked.
        if (a < m_in.original_count && b < m_in.original_count) {
            return;
        }

        const auto d = add(p, mul(floors[b].position, -1));

        // Too far, or two dry floors too far apart in height, is skipped.
        if (d[0] * d[0] + d[1] * d[1] > range * range
            || (!wet(floors[a]) && !wet(floors[b]) && std::abs(d[2]) > 2)) {
            return;
        }

        // The two must connect through water.
        if (!water_connection(m_in.scene, floors[a], floors[b], m_in.settings, m_domain)) {
            return;
        }

        floors[a].neighbours.push_back(b);
        floors[b].neighbours.push_back(a);
    }

    const WaterFloors& m_in;                      // The floors.
    const WaterDomain& m_domain;                  // The added water surface.
    float m_range = 0;                            // Bin size and link distance.
    std::map<Key, std::vector<unsigned>> m_bins;  // Floors linked so far, by bin.
};

// Floods from the anchors through the links; returns the floors reached, in order, marking each
// in `remap`.
std::vector<unsigned> flood_from_anchors(
    std::vector<EnvironmentFloorSample>& floors,
    unsigned original_count,
    std::vector<unsigned>& remap
) {
    std::vector<unsigned> pending;

    // Start from the anchors.
    for (unsigned a = 0; a < original_count; ++a) {
        // Only anchors.
        if (floors[a].anchor) {
            remap[a] = 0;
            pending.push_back(a);
        }
    }

    // Flood through the graph.
    for (unsigned i = 0; i < pending.size(); ++i) {
        const unsigned a = pending[i];

        // Each neighbour.
        for (auto b : floors[a].neighbours) {
            // Visited floors are skipped.
            if (remap[b] != ~0u) {
                continue;
            }

            remap[b] = 0;
            pending.push_back(b);

            // A crossing into or out of added water is marked as evidence.
            if ((a >= original_count) != (b >= original_count)
                && (wet(floors[a]) || wet(floors[b]))) {
                floors[b].evidence = 3;
            }

            // Added floors take their sky from where they were reached.
            if (b >= original_count) {
                floors[b].sky = floors[b].underwater ? 0.f : floors[a].sky;
                floors[b].lighting_labels = floors[a].lighting_labels;
            }
        }
    }

    return pending;
}

// Keeps only the floors reached from an anchor, renumbering their links.
void keep_reachable(std::vector<EnvironmentFloorSample>& floors, unsigned original_count) {
    std::vector<unsigned> remap(floors.size(), ~0u);
    auto pending = flood_from_anchors(floors, original_count, remap);

    std::sort(pending.begin(), pending.end());

    // Number the reached floors.
    for (unsigned i = 0; i < pending.size(); ++i) {
        remap[pending[i]] = i;
    }

    std::vector<EnvironmentFloorSample> reachable;

    // Keep each reached floor.
    for (auto a : pending) {
        auto floor = std::move(floors[a]);

        std::erase_if(floor.neighbours, [&](auto b) { return remap[b] == ~0u; });

        // Remap its edges.
        for (auto& b : floor.neighbours) {
            b = remap[b];
        }

        reachable.push_back(std::move(floor));
    }

    floors = std::move(reachable);
}
}  // namespace

void connect_reachable_water(
    std::span<const GameplayTriangle> triangles,
    std::vector<EnvironmentFloorSample>& floors,
    unsigned original_count,
    float spacing,
    const BakeTraversalSettings& traversal
) {
    const BakeScene geometry = solid_geometry(triangles);

    const Scene scene(geometry);
    BakeSettings settings;

    settings.traversal = traversal;
    const WaterFloors in{scene, floors, original_count, spacing, settings};

    fill_underwater_floor_gaps(in);
    const auto domain = prepare_added_floors(floors, original_count, spacing);

    WaterLinker(in, domain).link_all();
    keep_reachable(floors, original_count);

    scene.check_error();
}
}  // namespace openrac::lighting::bake_detail
