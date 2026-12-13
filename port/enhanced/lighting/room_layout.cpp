// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The room layout (room_layout.h): the playable floor, its wall-clearance field, the watershed into
// rooms and the medial graph through them.

#include "enhanced/lighting/room_layout.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <numbers>
#include <queue>
#include <stdexcept>
#include <tuple>

#include "common/profiler.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/parallel_each.h"
#include "enhanced/lighting/room_distance_field.h"

namespace openrac::lighting::bake_detail {
namespace {
constexpr unsigned kMissing = ~0u;
constexpr float kCoreClearance = 1.5f;

bool connected(
    std::span<const EnvironmentFloorSample> floors, unsigned a, unsigned b, bool geometry = false
) {
    return (geometry || floors[a].region == floors[b].region)
           && floors[a].underwater == floors[b].underwater
           && (floors[a].swimming_surface == floors[b].swimming_surface || floors[a].underwater)
           && (floors[a].underwater
               || std::abs(floors[a].position[2] - floors[b].position[2]) <= 2);
}

// Returns the floors that are not water surfaces, widest first.
std::vector<unsigned> clearance_order(
    std::span<const EnvironmentFloorSample> floors, std::span<const float> clearance
) {
    std::vector<unsigned> order;

    // List the floors that are not water surfaces.
    for (unsigned a = 0; a < floors.size(); ++a) {
        // Only those.
        if (!floors[a].swimming_surface) {
            order.push_back(a);
        }
    }

    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
        return clearance[a] > clearance[b];
    });

    return order;
}

// Returns the root of `a` in `parent`, halving the path.
unsigned find_root(std::vector<unsigned>& parent, unsigned a) {
    // Find the root, halving the path.
    while (parent[a] != a) {
        parent[a] = parent[parent[a]];
        a = parent[a];
    }

    return a;
}

// Sweep the wall-clearance field from its peaks down to the saddles where basins meet.
// Suppress shallow peaks from wall detail, while retaining the existing narrow-doorway cut.
std::vector<unsigned> watershed_seeds(
    std::span<const EnvironmentFloorSample> floors, std::span<const float> clearance
) {
    const auto order = clearance_order(floors, clearance);

    std::vector<unsigned> parent(floors.size(), kMissing);
    std::vector<unsigned> seeds;

    // Each floor starts alone.
    for (auto a : order) {
        parent[a] = a;

        // Join each connected neighbour already added.
        for (auto b : floors[a].neighbours) {
            // Neighbours not yet added, or not connected, are skipped.
            if (parent[b] == kMissing || !connected(floors, a, b, true)) {
                continue;
            }

            auto first = find_root(parent, a);
            auto second = find_root(parent, b);

            // Floors already joined are skipped.
            if (first == second) {
                continue;
            }

            // The lower peak joins the higher one.
            if (clearance[first] < clearance[second]
                || (clearance[first] == clearance[second] && first > second)) {
                std::swap(first, second);
            }

            const float peak = clearance[second];
            const float saddle = clearance[a];

            // A tall peak over a low saddle becomes a seed.
            if (peak >= kCoreClearance
                && (saddle < kCoreClearance || peak - saddle >= std::max(1.f, .25f * peak))) {
                seeds.push_back(second);
            }

            parent[second] = first;
        }
    }

    // Each remaining root with enough clearance is a seed.
    for (auto a : order) {
        // Only roots wide enough.
        if (parent[a] == a && clearance[a] >= kCoreClearance) {
            seeds.push_back(a);
        }
    }

    std::sort(seeds.begin(), seeds.end());

    return seeds;
}
}  // namespace

void RoomLayout::rebuild_medial(
    const BakeScene& source,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    unsigned threads
) {
    const Scene scene(
        source,
        settings.sunlight_direction,
        SceneOptions{.threads = threads, .prepare_emission_averages = false}
    );
    rebuild_medial(scene, floors, settings);
}

RoomLayout prepare_room_layout(
    const BakeScene& source,
    std::vector<EnvironmentFloorSample>& floors,
    const BakeSettings& settings,
    unsigned threads,
    const BakeScene* gameplay_collision
) {
    const profiling::Zone timing("Prepare room layout");

    const Scene scene(
        source,
        settings.sunlight_direction,
        SceneOptions{.threads = threads, .prepare_emission_averages = false}
    );
    floors = connected_room_floors(scene, floors, settings);
    const auto collision =
        gameplay_collision
            ? std::make_unique<Scene>(
                  *gameplay_collision,
                  settings.sunlight_direction,
                  SceneOptions{.threads = threads, .prepare_emission_averages = false}
              )
            : nullptr;
    auto layout = room_layout(scene, floors, settings, false, true, collision.get());

    // Record each floor's island.
    for (unsigned a = 0; a < floors.size(); ++a) {
        floors[a].island = layout.owners[a];
        floors[a].island_clearance = layout.clearance[a];
        floors[a].height_bounds = layout.height_bounds[a];
    }

    return layout;
}

namespace {
// Measures the floors and grows them into rooms.
class LayoutBuilder {
public:
    // Builds into `result`, sized for the floors; `reflection_watershed` grows regions by watershed.
    LayoutBuilder(
        const Scene& scene,
        std::span<const EnvironmentFloorSample> floors,
        const BakeSettings& settings,
        bool reflection_watershed,
        RoomLayout& result
    )
        : m_scene(scene),
          m_floors(floors),
          m_settings(settings),
          m_reflection_watershed(reflection_watershed),
          m_result(result) {
        result.owners.resize(floors.size(), kMissing);
        result.clearance.resize(floors.size(), 12);
        result.ceilings.resize(floors.size(), std::numeric_limits<float>::infinity());
        result.height_bounds.resize(floors.size());
    }

    // Sets floor `a`'s height bounds, clearance and ceiling from its own rays.
    void measure_floor(std::size_t a) {
        const auto& floors = m_floors;
        const auto& scene = m_scene;
        auto& result = m_result;

        result.height_bounds[a] = floors[a].height_bounds.value_or(
            Float2{floors[a].position[2] - .8f, floors[a].position[2] + 3.8f}
        );

        const auto& water = floors[a].water_height;

        // Underwater floors stop at the water.
        if (floors[a].underwater && water) {
            result.height_bounds[a][1] = std::min(result.height_bounds[a][1], *water - .25f);
        }

        auto eye = floors[a].position;

        eye[2] += 1.25f;
        result.clearance[a] = room_wall_distance(scene, eye).distance;
        // Match the original height extension: a locally continuous roof plus surrounding
        // enclosure is evidence of an interior. Tall walls alone never raise the analysis space.
        raise_interior_ceiling(a, eye);

        // Check each neighbour.
        for (auto b : floors[a].neighbours) {
            // A neighbour outside the list is an error.
            if (b >= floors.size()) {
                throw std::runtime_error("invalid room floor edge");
            }
        }
    }

    // Wide floor cores cannot connect through a narrow doorway. Local exposure changes have no
    // role here: a patch of foliage or skylight must not create a separate reflection room. Floods
    // a new room from `first`; `cores` keeps it to wide floors.
    void flood(unsigned first, bool cores) {
        const auto& floors = m_floors;
        const auto reflection_watershed = m_reflection_watershed;
        auto& result = m_result;

        const auto id = static_cast<unsigned>(result.rooms.size());

        result.rooms.emplace_back();
        std::queue<unsigned> pending;

        pending.push(first);
        result.owners[first] = id;

        // Flood from the start.
        while (!pending.empty()) {
            const auto a = pending.front();

            pending.pop();
            result.rooms.back().push_back(a);

            // Each neighbour.
            for (auto b : floors[a].neighbours) {
                // Owned, unconnected, or narrow core floors are skipped.
                if (result.owners[b] != kMissing || !connected(floors, a, b, reflection_watershed)
                    || (cores && result.clearance[b] < kCoreClearance)) {
                    continue;
                }

                result.owners[b] = id;
                pending.push(b);
            }
        }
    }

    // Flood by decreasing saddle clearance, then by distance travelled along the floor. Preclaim
    // the seeds so a neighbouring basin cannot consume another peak.
    void grow_watershed() {
        const auto& floors = m_floors;
        auto& result = m_result;
        auto& fronts = m_fronts;

        const auto seeds = watershed_seeds(floors, result.clearance);

        // Each seed starts a room.
        for (auto a : seeds) {
            result.owners[a] = static_cast<unsigned>(result.rooms.size());
            result.rooms.push_back({a});
        }

        // Grow each seed.
        for (auto a : seeds) {
            expand(a, result.owners[a], result.clearance[a], 0);
        }

        // Take the best front.
        while (!fronts.empty()) {
            const auto [level, distance, room, a] = fronts.top();
            fronts.pop();

            // Unowned floors join its room.
            if (result.owners[a] == kMissing) {
                result.owners[a] = room;
                result.rooms[room].push_back(a);
                expand(a, room, -level, distance);
            }
        }
    }

    // Grow the fixed-clearance GI cores into boundary strips and corridor approaches.
    void spread_owners() {
        const auto& floors = m_floors;
        const auto reflection_watershed = m_reflection_watershed;
        auto& result = m_result;

        std::queue<unsigned> pending;

        // Queue the owned floors.
        for (unsigned a = 0; a < floors.size(); ++a) {
            // Only owned ones.
            if (result.owners[a] != kMissing) {
                pending.push(a);
            }
        }

        // Spread owners to their neighbours.
        while (!pending.empty()) {
            const auto a = pending.front();

            pending.pop();

            // Each neighbour.
            for (auto b : floors[a].neighbours) {
                // Owned or unconnected floors are skipped.
                if (result.owners[b] != kMissing
                    || !connected(floors, a, b, reflection_watershed)) {
                    continue;
                }

                result.owners[b] = result.owners[a];
                result.rooms[result.owners[a]].push_back(b);
                pending.push(b);
            }
        }
    }

private:
    // Match the original height extension: a locally continuous roof plus surrounding enclosure
    // is evidence of an interior. Tall walls alone never raise the analysis space.
    void raise_interior_ceiling(std::size_t a, Float3 eye) {
        const auto& floors = m_floors;
        const auto& scene = m_scene;
        const auto& settings = m_settings;
        auto& result = m_result;

        const auto roof = scene.trace(eye, {0, 0, 1}, settings.ray_bias, 64);

        // A roof at least 1.5 units up over a dark floor may be an interior.
        if (roof.hit.geomID != RTC_INVALID_GEOMETRY_ID && roof.ray.tfar >= 1.5f
            && floors[a].sky <= .1875f) {
            unsigned covered = 1;
            unsigned walls = 0;

            // Probe the roof around the eye.
            for (auto shift : {Float2{-.5f, 0}, Float2{.5f, 0}, Float2{0, -.5f}, Float2{0, .5f}}) {
                auto start = eye;

                start[0] += shift[0];
                start[1] += shift[1];
                const auto hit = scene.trace(start, {0, 0, 1}, settings.ray_bias, 64);

                covered += hit.hit.geomID != RTC_INVALID_GEOMETRY_ID
                           && std::abs(hit.ray.tfar - roof.ray.tfar) <= 4;
            }

            // Look for walls in eight directions.
            for (unsigned ray = 0; ray < 8; ++ray) {
                const float angle = float(ray) * std::numbers::pi_v<float> / 4;

                walls += scene.occluded(
                    eye, {std::cos(angle), std::sin(angle), 0}, settings.ray_bias, 32
                );
            }

            // A continuous roof and at least five walls raise the ceiling.
            if (covered >= 4 && walls >= 5) {
                result.ceilings[a] = eye[2] + roof.ray.tfar;
                result.height_bounds[a][1] = std::max(
                    result.height_bounds[a][1],
                    std::min(result.height_bounds[a][1] + 32, result.ceilings[a])
                );
            }
        }
    }

    // Queues the unowned, connected neighbours of floor `a` as fronts of `room`.
    void expand(unsigned a, unsigned room, float level, float distance) {
        const auto& floors = m_floors;
        const auto& result = m_result;
        auto& fronts = m_fronts;

        // Each neighbour.
        for (auto b : floors[a].neighbours) {
            // Unowned and connected.
            if (result.owners[b] == kMissing && connected(floors, a, b, true)) {
                const auto delta = add(floors[a].position, mul(floors[b].position, -1));

                fronts.emplace(
                    -std::min(level, result.clearance[b]),
                    distance + std::sqrt(dot(delta, delta)),
                    room,
                    b
                );
            }
        }
    }

    using Front = std::tuple<float, float, unsigned, unsigned>;

    const Scene& m_scene;                              // Visible geometry.
    std::span<const EnvironmentFloorSample> m_floors;  // The floors.
    const BakeSettings& m_settings;                    // Ray bias.
    bool m_reflection_watershed = false;               // Grow regions by watershed.
    RoomLayout& m_result;                              // The layout.
    std::priority_queue<Front, std::vector<Front>, std::greater<Front>>
        m_fronts;  // Watershed fronts.
};
}  // namespace

// NOLINTNEXTLINE(readability-function-size): six inputs, a public API the baker and tests call
RoomLayout room_layout(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    bool build_medial,
    bool reflection_watershed,
    const Scene* receiver_collision
) {
    RoomLayout result;
    LayoutBuilder builder(scene, floors, settings, reflection_watershed, result);

    // Each floor's clearance and ceiling come from its own rays: floors run in parallel.
    parallel_each(floors.size(), [&](std::size_t a) { builder.measure_floor(a); });

    const bool partition_cores = std::any_of(floors.begin(), floors.end(), [](const auto& floor) {
        return !floor.lighting_labels.has_value();
    });

    // A continuous swimming volume is not partitioned by its uneven basin floor or shoreline clutter.
    for (unsigned a = 0; a < floors.size(); ++a) {
        // Water surfaces flood on their own.
        if (result.owners[a] == kMissing && floors[a].swimming_surface) {
            builder.flood(a, false);
        }
    }

    // Reflections grow regions by watershed.
    if (reflection_watershed) {
        builder.grow_watershed();
    } else if (partition_cores) {
        // Wide unowned floors flood their own rooms.
        for (unsigned a = 0; a < floors.size(); ++a) {
            // Only those.
            if (result.owners[a] == kMissing && result.clearance[a] >= kCoreClearance) {
                builder.flood(a, true);
            }
        }
    }

    builder.spread_owners();

    // A narrow pipe with no wide core is still one connected playable space.
    for (unsigned a = 0; a < floors.size(); ++a) {
        // Floors still unowned flood their own rooms.
        if (result.owners[a] == kMissing) {
            builder.flood(a, false);
        }
    }

    // Watershed regions merge small rooms.
    if (reflection_watershed) {
        merge_small_watershed_regions(
            floors, result, receiver_collision ? receiver_collision : &scene, settings
        );
    }

    // Build the medial graph when asked.
    if (build_medial) {
        result.rebuild_medial(scene, floors, settings);
    }

    return result;
}

unsigned RoomLayout::centre(std::span<const EnvironmentFloorSample> floors, unsigned id) const {
    const auto& room = rooms.at(id);
    Float3 mean{};
    float weight = 0;

    // Sum the positions.
    for (auto a : room) {
        const float w = 1;

        mean = add(mean, mul(floors[a].position, w));
        weight += w;
    }

    mean = mul(mean, 1 / weight);
    unsigned best = room.front();
    float best_score = -std::numeric_limits<float>::infinity();

    // Score each floor.
    for (auto a : room) {
        const auto delta = add(floors[a].position, mul(mean, -1));
        // Once comfortably clear of walls, prefer the room centre instead of chasing
        // the largest open-sky radius at an outdoor edge.
        const float score = std::min(clearance[a], 8.f) - .25f * std::sqrt(dot(delta, delta));

        // Keep the best.
        if (score > best_score) {
            best = a;
            best_score = score;
        }
    }

    return best;
}

ProbeFrame RoomLayout::frame(
    std::span<const EnvironmentFloorSample> /*floors*/, unsigned room, Float3 position, float radius
) const {
    float nearest = radius * radius;
    ProbeFrame result;

    // Find the room's nearest medial edge.
    for (const auto edge : medial_edges) {
        // Only its own.
        if (medial_owners[edge[0]] != room) {
            continue;
        }

        const auto a = medial_points[edge[0]];
        const auto b = medial_points[edge[1]];
        const auto delta = add(b, mul(a, -1));
        const float length_squared = delta[0] * delta[0] + delta[1] * delta[1];

        // Short edges are skipped.
        if (length_squared < .01f) {
            continue;
        }

        const auto relative = add(position, mul(a, -1));
        const float t = std::clamp(dot(relative, delta) / dot(delta, delta), 0.f, 1.f);
        const auto distance = add(relative, mul(delta, -t));
        const float score = dot(distance, distance);

        // Keep the nearest.
        if (score < nearest) {
            nearest = score;
            const float length = std::sqrt(length_squared);

            result.axis = {delta[0] / length, delta[1] / length};
        }
    }

    return result;
}
}  // namespace openrac::lighting::bake_detail
