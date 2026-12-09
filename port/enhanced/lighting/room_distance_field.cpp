// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Sparse walkable-layer samples of the unsigned wall distance field.

#include "enhanced/lighting/room_distance_field.h"

#include <atomic>
#include <cfenv>
#include <exception>
#include <map>
#include <mutex>
#include <queue>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/parallel_each.h"
#include "enhanced/lighting/room_layout.h"

namespace openrac::lighting::bake_detail {
namespace {
constexpr unsigned kMaximumSamples = 256000;
using Cell = std::tuple<unsigned, int, int>;

// The normal support window stays narrow; floor-following repairs allow a bounded deeper dip.
std::optional<Float3> supporting_floor(
    const Scene& scene, Float3 p, const BakeSettings& settings, float maximum_drop = .75f
) {
    p[2] += .75f;
    const auto hit = scene.trace(p, {0, 0, -1}, settings.ray_bias, .75f + maximum_drop);

    // A miss or a steep surface is no floor.
    if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID
        || std::abs(unit({hit.hit.Ng_x, hit.hit.Ng_y, hit.hit.Ng_z})[2]) < .65f) {
        return {};
    }

    p[2] -= hit.ray.tfar;
    auto start = p;

    start[2] += .05f;

    // A floor under a low ceiling is no floor.
    if (scene.occluded(start, {0, 0, 1}, settings.ray_bias, 2.55f)) {
        return {};
    }

    return p;
}

float cell_size(std::span<const EnvironmentFloorSample> floors) {
    std::vector<float> lengths;

    // Gather the length of each floor edge.
    for (unsigned a = 0; a < floors.size(); ++a) {
        // Each neighbour.
        for (auto b : floors[a].neighbours) {
            // A neighbour outside the list is an error.
            if (b >= floors.size()) {
                throw std::runtime_error("invalid distance-field floor edge");
            }

            const auto d = add(floors[b].position, mul(floors[a].position, -1));

            // Count each flat edge once.
            if (b > a && d[0] * d[0] + d[1] * d[1] > .01f) {
                lengths.push_back(std::hypot(d[0], d[1]));
            }
        }
    }

    // Without edges the cell is one unit.
    if (lengths.empty()) {
        return 1;
    }

    const auto middle = lengths.begin() + lengths.size() / 2;

    std::nth_element(lengths.begin(), middle, lengths.end());

    return std::clamp(*middle * .5f, .5f, 1.f);
}

// Locate ridges where opposing nearest-boundary features meet. Project onto their bisector
// to recover subcell centres; world-space support and visibility validate every movement.
void refine_ridges(RoomDistanceField& field, const Scene& scene, const BakeSettings& settings) {
    std::vector<RoomWallDistance> samples;

    // Gather each node's nearest wall.
    for (const auto& n : field.nodes) {
        samples.push_back(n.wall);
    }

    // Each node moves only itself and reads the unmoved samples, so nodes run in parallel.
    parallel_each(field.nodes.size(), [&](std::size_t index) {
        auto& node = field.nodes[index];

        // Swimming rooms keep their nodes.
        if (field.swimming_rooms[node.room]) {
            return;  // Water is an authored support plane; projecting it onto solid floor would sink it.
        }

        auto eye = node.position;
        eye[2] += 1.25f;
        float best = -1;
        Float3 selected = node.position;

        // Try each pair of neighbours.
        for (auto a : node.neighbours) {
            // Against each later one.
            for (auto b : node.neighbours) {
                // Both need a wall.
                if (b <= a || !samples[a].found || !samples[b].found) {
                    continue;
                }

                const auto va = add(samples[a].closest, mul(eye, -1));
                const auto vb = add(samples[b].closest, mul(eye, -1));
                const float length = std::sqrt(dot(va, va) * dot(vb, vb));

                // Too-short spans are skipped.
                if (length < .01f) {
                    continue;
                }

                const float opposition = -dot(va, vb) / length;

                // The walls must face each other.
                if (opposition < .3f) {
                    continue;
                }

                const auto across = add(samples[b].closest, mul(samples[a].closest, -1));

                // The gap must be at least a cell wide.
                if (dot(across, across) < field.step * field.step) {
                    continue;
                }

                const auto middle = mul(add(samples[a].closest, samples[b].closest), .5f);
                auto p =
                    add(eye,
                        mul(across, -dot(add(eye, mul(middle, -1)), across) / dot(across, across)));
                p[2] = node.position[2];
                const auto delta = add(p, mul(node.position, -1));

                // The point must stay within three quarters of a cell.
                if (dot(delta, delta) > .5625f * field.step * field.step) {
                    continue;
                }

                const float score = opposition - dot(delta, delta) / (field.step * field.step);

                // Keep only a better score.
                if (score <= best) {
                    continue;
                }

                // The point must be in the room.
                if (!field.contains(p, node.room)) {
                    continue;
                }

                const auto floor = supporting_floor(scene, p, settings);

                // It must stand on a floor reachable from the node.
                if (!floor || !room_path_clear(scene, node.position, *floor, settings)) {
                    continue;
                }

                auto query = *floor;
                query[2] += 1.25f;
                const auto wall = room_wall_distance(scene, query);

                // It must not be closer to a wall.
                if (wall.distance + .05f < node.wall.distance) {
                    continue;
                }

                // Ridge projection is geometric refinement, not a topology edit. Validate
                // against the current neighbours, including ones already refined, so the
                // later compaction pass cannot sever a corridor by dropping moved edges.
                const bool connected = std::all_of(
                    node.neighbours.begin(), node.neighbours.end(), [&](unsigned neighbour) {
                        const auto p = field.nodes[neighbour].position;
                        return field.connects(*floor, p, node.room)
                               && field.path_clear(scene, *floor, p, node.room, settings)
                               && field.path_clear(scene, p, *floor, node.room, settings);
                    }
                );

                // It must stay connected.
                if (!connected) {
                    continue;
                }

                best = score;
                selected = *floor;
                node.wall = wall;
            }
        }

        // Move the node to the best point.
        if (best >= 0) {
            node.position = selected;
            node.ridge = true;
        }
    });
}

// Two samples may project onto the same ridge point. Coalesce them before extracting topology
// so coincident cells do not become artificial junctions or zero-length branches.
void compact(RoomDistanceField& field, const Scene& scene, const BakeSettings& settings) {
    using Key = std::tuple<unsigned, int, int, int>;
    std::map<Key, unsigned> index;
    std::vector<unsigned> remap;
    std::vector<RoomFieldNode> nodes;
    const float scale = 20 / field.step;

    // Merge nodes that share a key.
    for (const auto& n : field.nodes) {
        Key key{
            n.room,
            int(std::round(n.position[0] * scale)),
            int(std::round(n.position[1] * scale)),
            int(std::round(n.position[2] * scale))
        };
        const auto [it, added] = index.try_emplace(key, static_cast<unsigned>(nodes.size()));
        remap.push_back(it->second);

        // The first node with a key is kept.
        if (added) {
            nodes.push_back(n);
            nodes.back().neighbours.clear();
        } else {
            nodes[it->second].ridge = nodes[it->second].ridge || n.ridge;
        }
    }

    // Remap each edge.
    for (unsigned a = 0; a < field.nodes.size(); ++a) {
        // Each neighbour.
        for (auto b : field.nodes[a].neighbours) {
            // Edges inside one merged node are dropped.
            if (remap[a] != remap[b]) {
                nodes[remap[a]].neighbours.push_back(remap[b]);
            }
        }
    }

    parallel_each(nodes.size(), [&](std::size_t a) {
        auto& row = nodes[a].neighbours;
        std::sort(row.begin(), row.end());
        row.erase(std::unique(row.begin(), row.end()), row.end());
        std::erase_if(row, [&](auto b) {
            return !field.connects(nodes[a].position, nodes[b].position, nodes[a].room)
                   || !field.path_clear(
                       scene, nodes[a].position, nodes[b].position, nodes[a].room, settings
                   );
        });
    });

    // The checks above run from each end, and the body check is not symmetric: keep an edge
    // only when it passed from both ends, so a path may walk it either way.
    std::vector<std::vector<unsigned>> kept(nodes.size());

    // Keep only edges both ends agree on.
    for (unsigned a = 0; a < nodes.size(); ++a) {
        // Each neighbour.
        for (auto b : nodes[a].neighbours) {
            // The other end must list this node too.
            if (std::binary_search(nodes[b].neighbours.begin(), nodes[b].neighbours.end(), a)) {
                kept[a].push_back(b);
            }
        }
    }

    // Store the kept edges.
    for (unsigned a = 0; a < nodes.size(); ++a) {
        nodes[a].neighbours = std::move(kept[a]);
    }

    field.nodes = std::move(nodes);
}

// Overlapping body/head rays catch walls lying exactly on a floor-sampling boundary.
bool floor_step_clear(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings, float body_height = 2.5f
) {
    constexpr float kRayOverlap = .05f;
    const auto delta = add(b, mul(a, -1));
    const float length = std::sqrt(dot(delta, delta));

    // A zero-length step is clear.
    if (length <= .001f) {
        return true;
    }

    const auto direction = mul(delta, 1 / length);

    // Check at half and full body height.
    for (float height : {body_height * .5f, body_height}) {
        auto body = add(a, mul(direction, -kRayOverlap));
        auto reverse_body = add(b, mul(direction, kRayOverlap));

        body[2] += height;
        reverse_body[2] += height;

        // Near-ray bias can hide an obstacle next to one padded endpoint. The medial graph
        // stores undirected edges, so both traversal directions must agree on body clearance.
        if (scene.occluded(body, direction, settings.ray_bias, length + kRayOverlap * 2)
            || scene.occluded(
                reverse_body, mul(direction, -1), settings.ray_bias, length + kRayOverlap * 2
            )) {
            return false;
        }
    }

    return true;
}

// Walking contact follows the local floor at the player's radius. A flat foot plane starts
// side clearance rays inside rounded pipe floors, even when the centre has full headroom.
bool floor_body_path_clear(const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings) {
    const auto delta = add(b, mul(a, -1));
    const float horizontal = std::hypot(delta[0], delta[1]);

    const Float3 side = horizontal > .001f
                            ? Float3{-delta[1] / horizontal, delta[0] / horizontal, 0}
                            : Float3{1, 0, 0};
    const float radius = settings.traversal.player_radius;
    constexpr float slope = .65f, margin = .06f;  // Same support slope/contact margin as inference.
    const float rise = radius * std::sqrt(1 - slope * slope) / slope;

    const auto endpoint_clear = [&](Float3 endpoint, Float3 lateral) {
        auto foot = add(endpoint, lateral);
        const float length = std::sqrt(dot(lateral, lateral));

        // A real step finds the floor under its far end.
        if (length > .001f) {
            auto start = foot;

            start[2] += rise + margin;
            const auto support =
                scene.trace(start, {0, 0, -1}, settings.ray_bias, 2 * rise + 2 * margin);

            // Raise the foot to the floor.
            if (support.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
                foot[2] = std::max(foot[2], start[2] - support.ray.tfar);
            }
        }

        foot[2] += margin;
        const float clearance = endpoint[2] + settings.traversal.player_height - foot[2];

        // The body must fit above the foot.
        if (clearance <= 0 || scene.occluded(foot, {0, 0, 1}, settings.ray_bias, clearance)) {
            return false;
        }

        auto body = endpoint;
        body[2] += settings.traversal.player_height * .5f;

        // And the body must reach the side without a hit.
        if (length > .001f
            && scene.occluded(body, mul(lateral, 1 / length), settings.ray_bias, length)) {
            return false;
        }

        return true;
    };

    // Endpoint clearance must not depend on the direction of the next edge. In particular,
    // a wall parallel to a short escape edge must still block a root inside player radius.
    for (auto endpoint : {a, b}) {
        // Check each side of the endpoint.
        for (Float3 lateral :
             {Float3{radius, 0, 0}, {-radius, 0, 0}, {0, radius, 0}, {0, -radius, 0}}) {
            // One blocked side fails.
            if (!endpoint_clear(endpoint, lateral)) {
                return false;
            }
        }
    }

    // Walk three lanes across the body's width.
    for (float offset : {-radius, 0.f, radius}) {
        const auto from = add(a, mul(side, offset)), to = add(b, mul(side, offset));

        // Both endpoints of the lane.
        for (auto endpoint : {a, b}) {
            // One blocked endpoint fails.
            if (!endpoint_clear(endpoint, mul(side, offset))) {
                return false;
            }
        }

        // The lane's step must be clear.
        if (!floor_step_clear(scene, from, to, settings, settings.traversal.player_height)) {
            return false;
        }
    }

    return true;
}

bool waterline_path_clear(const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings) {
    const auto delta = add(b, mul(a, -1));
    const float horizontal = std::hypot(delta[0], delta[1]);

    const Float3 side = horizontal > .001f
                            ? Float3{-delta[1] / horizontal, delta[0] / horizontal, 0}
                            : Float3{1, 0, 0};

    // Walk three lanes across the body's width.
    for (float offset :
         {-settings.traversal.player_radius, 0.f, settings.traversal.player_radius}) {
        // Each lane must clear a low step.
        if (!floor_step_clear(
                scene, add(a, mul(side, offset)), add(b, mul(side, offset)), settings, .15f
            )) {
            return false;
        }
    }

    return true;
}
}  // namespace

bool RoomDistanceField::contains(Float3 position, unsigned room) const {
    // Cell boundaries belong to either neighbour; rounding a half-cell must not make edges directional.
    const float x = position[0] / step, y = position[1] / step;
    constexpr float kHalfCell = .5001f;

    // Each nearby cell on X.
    for (int cx = int(std::ceil(x - kHalfCell)); cx <= int(std::floor(x + kHalfCell)); ++cx) {
        // And on Y.
        for (int cy = int(std::ceil(y - kHalfCell)); cy <= int(std::floor(y + kHalfCell)); ++cy) {
            const auto cell = domain.find({room, cx, cy});

            // A cell of the room with a height within 0.75 units.
            if (cell != domain.end()
                && std::any_of(cell->second.begin(), cell->second.end(), [&](float z) {
                       return std::abs(z - position[2]) <= .75f;
                   })) {
                return true;
            }
        }
    }

    return false;
}

bool RoomDistanceField::connects(Float3 a, Float3 b, unsigned room) const {
    const auto delta = add(b, mul(a, -1));

    const auto steps =
        std::max(1u, unsigned(std::ceil(std::sqrt(dot(delta, delta)) / (.5f * step))));
    // Coalescing the real and generated basin-bed lattices can leave one cell of missing
    // column evidence. A submerged body sweep may span that short sampling gap, while
    // endpoints must still lie in known water. Wider unsupported gaps remain disconnected.
    const bool submerged = water_footprint && room < submerged_rooms.size() && submerged_rooms[room]
                           && contains(a, room) && contains(b, room);
    float missing = 0;
    const float interval = std::sqrt(dot(delta, delta)) / float(steps);

    // Walk the line in steps.
    for (unsigned i = 0; i <= steps; ++i) {
        // Count the length outside the room.
        if (!contains(add(a, mul(delta, float(i) / float(steps))), room)) {
            missing += interval;

            // Only submerged rooms allow gaps, up to one and a half cells.
            if (!submerged || missing > 1.5f * step) {
                return false;
            }
        } else {
            missing = 0;
        }
    }

    return true;
}

std::optional<Float3> room_floor_position(
    const Scene& scene, Float3 p, const BakeSettings& settings
) {
    return supporting_floor(scene, p, settings);
}

bool room_path_clear(const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings) {
    const auto d = add(b, mul(a, -1));
    const float length = std::sqrt(dot(d, d));

    // A zero-length path is clear.
    if (length < .001f) {
        return true;
    }

    // Cast at two heights.
    for (float height : {1.25f, 2.5f}) {
        auto start = a;

        start[2] += height;

        // A hit blocks the path.
        if (scene.occluded(
                start,
                mul(d, 1 / length),
                settings.ray_bias,
                std::max(settings.ray_bias, length - .01f)
            )) {
            return false;
        }
    }

    const unsigned steps = std::max(1u, unsigned(std::ceil(length / .75f)));

    // Check the floor along the path.
    for (unsigned i = 1; i < steps; ++i) {
        const auto p = add(a, mul(d, float(i) / float(steps)));
        const auto floor = supporting_floor(scene, p, settings);

        // The floor must stay within 0.75 units.
        if (!floor || std::abs((*floor)[2] - p[2]) > .75f) {
            return false;
        }
    }

    return true;
}

// Tests both endpoint margins because the room graph stores undirected connections.
bool room_body_path_clear(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings, bool swimming
) {
    // Swimming uses half-height clearance at the water surface.
    const float height = settings.traversal.player_height * (swimming ? .5f : 1.f);
    const auto d = add(b, mul(a, -1));
    const float horizontal = std::hypot(d[0], d[1]);

    const Float3 side =
        horizontal > .001f ? Float3{-d[1] / horizontal, d[0] / horizontal, 0} : Float3{1, 0, 0};

    // Walk three lanes across the body's width.
    for (float offset :
         {-settings.traversal.player_radius, 0.f, settings.traversal.player_radius}) {
        const auto from = add(a, mul(side, offset)), to = add(b, mul(side, offset));

        // Endpoint headroom also catches horizontal ceilings between the sweep's ray heights.
        for (auto p : {from, to}) {
            p[2] += .05f;

            // The body must fit above the lane's start.
            if (scene.occluded(p, {0, 0, 1}, settings.ray_bias, height - .05f)) {
                return false;
            }
        }

        // And the lane's step must be clear.
        if (!floor_step_clear(scene, from, to, settings, height)) {
            return false;
        }
    }

    return true;
}

bool room_supported_path_clear(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings
) {
    // A clear floor path is enough.
    if (room_path_clear(scene, a, b, settings) && floor_body_path_clear(scene, a, b, settings)) {
        return true;
    }

    // Match inference's bounded step sweep above the higher support. A diagonal body
    // sweep incorrectly strikes the riser when stepping onto or off a short ledge.
    if (std::hypot(a[0] - b[0], a[1] - b[1]) > .75f || std::abs(a[2] - b[2]) > 2
        || std::abs(a[2] - b[2]) < .05f) {
        return false;
    }

    // Otherwise both ends must stand on floor.
    for (auto p : {a, b}) {
        const auto floor = supporting_floor(scene, p, settings);

        // Within 0.1 units of it.
        if (!floor || std::abs((*floor)[2] - p[2]) > .1f) {
            return false;
        }
    }

    auto high_a = a, high_b = b;
    constexpr float slope = .65f;

    const float contact = std::max(
        .2f, .06f + settings.traversal.player_radius * std::sqrt(1 - slope * slope) / slope
    );
    high_a[2] = high_b[2] = std::max(a[2], b[2]) + contact;

    // The raised body path must be clear.
    if (!room_body_path_clear(scene, high_a, high_b, settings)) {
        return false;
    }

    // Check the support at seven points along the path.
    for (unsigned i = 0; i <= 6; ++i) {
        auto p = add(a, mul(add(b, mul(a, -1)), float(i) / 6));

        p[2] = std::max(a[2], b[2]);
        p[2] += .05f;
        const auto support = scene.trace(p, {0, 0, -1}, settings.ray_bias, 2.1f);

        // Each point needs support below.
        if (support.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
            return false;
        }

        auto start = p;

        start[2] = std::min(a[2], b[2]) + settings.traversal.player_height;
        const float rise = std::abs(a[2] - b[2]);

        // And room to rise to it.
        if (scene.occluded(start, {0, 0, 1}, settings.ray_bias, rise)) {
            return false;
        }
    }

    return true;
}

bool RoomDistanceField::path_clear(
    const Scene& scene, Float3 a, Float3 b, unsigned room, const BakeSettings& settings
) const {
    // Rooms without swimming use the floor tests.
    if (!swimming_rooms[room]) {
        return water_footprint ? room_supported_path_clear(scene, a, b, settings)
                               : room_path_clear(scene, a, b, settings);
    }

    // Surface swimming with water footprints checks the waterline too.
    if (water_footprint && !submerged_rooms[room]) {
        // Require both waterline clearance and room for a swimmer. Bridges only remain
        // connected when their clearance permits passage.
        auto immersed_a = a, immersed_b = b;

        immersed_a[2] -= settings.traversal.player_height * .25f;
        immersed_b[2] -= settings.traversal.player_height * .25f;
        return connects(a, b, room) && room_body_path_clear(scene, a, b, settings, true)
               && room_body_path_clear(scene, immersed_a, immersed_b, settings, true)
               && waterline_path_clear(scene, a, b, settings);
    }

    return room_body_path_clear(scene, a, b, settings, true);
}

std::vector<Float3> room_floor_path(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings
) {
    constexpr float kMaximumDip = 2;  // Same vertical step bound as floor-component connectivity.
    constexpr float kSamplingStep = .75f;  // Match the existing walkable-path support interval.
    const auto delta = add(b, mul(a, -1));

    const unsigned steps =
        std::max(1u, unsigned(std::ceil(std::hypot(delta[0], delta[1]) / kSamplingStep)));
    std::vector<Float3> path;

    // Find the floor at each step.
    for (unsigned i = 0; i <= steps; ++i) {
        const auto p = supporting_floor(
            scene, add(a, mul(delta, float(i) / float(steps))), settings, kMaximumDip
        );

        // Endpoints must remain on their original storey even when the route dips between them.
        if (!p || ((i == 0 || i == steps) && std::abs((*p)[2] - (i ? b[2] : a[2])) > .75f)) {
            return {};
        }

        // A deep dip or a blocked step ends the path.
        if (!path.empty()
            && (std::abs((*p)[2] - path.back()[2]) > kMaximumDip
                || !floor_step_clear(scene, path.back(), *p, settings))) {
            return {};
        }

        path.push_back(*p);
    }

    return path;
}

RoomDistanceField room_distance_field(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const RoomLayout& layout,
    const BakeSettings& settings
) {
    RoomDistanceField result;

    result.water_footprint = layout.medial_water_footprint;
    result.swimming_rooms.resize(layout.rooms.size());
    result.submerged_rooms.resize(layout.rooms.size());
    result.water_heights.resize(layout.rooms.size());

    // Mark each room's swimming state.
    for (unsigned room = 0; room < layout.rooms.size(); ++room) {
        result.swimming_rooms[room] =
            std::any_of(layout.rooms[room].begin(), layout.rooms[room].end(), [&](auto id) {
                return floors[id].swimming_surface;
            });
        result.submerged_rooms[room] = floors[layout.rooms[room].front()].underwater;
        result.water_heights[room] = floors[layout.rooms[room].front()].water_height;
    }

    result.step = cell_size(floors);
    std::map<Cell, std::vector<unsigned>> cells;
    const float radius = result.step;

    // A candidate is skipped only for an earlier node of its own cell, so cells are independent:
    // each walks its candidates in the original order, and the accepted nodes are then numbered
    // in that order, exactly as one serial pass would.
    struct Candidate {
        unsigned source;
        int x, y;
        std::optional<RoomFieldNode> node;  // set when accepted
    };

    std::vector<Candidate> candidates;
    std::map<Cell, std::vector<std::size_t>> cell_candidates;

    // Spread each floor over the cells within its radius.
    for (unsigned source = 0; source < floors.size(); ++source) {
        const auto base = floors[source].position;
        const unsigned room = layout.owners[source];

        // Each cell on X.
        for (int x = int(std::ceil((base[0] - radius) / result.step));
             x <= int(std::floor((base[0] + radius) / result.step));
             ++x) {
            // And on Y.
            for (int y = int(std::ceil((base[1] - radius) / result.step));
                 y <= int(std::floor((base[1] + radius) / result.step));
                 ++y) {
                const auto key = Cell{room, x, y};

                // Surface swimmers add their own height.
                if (result.water_footprint && floors[source].swimming_surface
                    && !floors[source].underwater) {
                    result.domain[key].push_back(base[2]);
                }

                // Underwater floors fill the column up to the water.
                if (result.water_footprint && floors[source].underwater
                    && floors[source].water_height) {
                    const float top =
                        std::min(base[2] + 64.f, *floors[source].water_height - 1.25f);

                    // One height per step.
                    for (float z = base[2]; z <= top; z += result.step) {
                        result.domain[key].push_back(z);
                    }
                }

                cell_candidates[key].push_back(candidates.size());
                candidates.push_back({source, x, y, {}});
            }
        }
    }

    std::vector<const std::vector<std::size_t>*> cell_list;

    // List the cells.
    for (const auto& [key, list] : cell_candidates) {
        cell_list.push_back(&list);
    }

    parallel_each(cell_list.size(), [&](std::size_t c) {
        std::vector<float> heights;  // accepted floor heights in this cell

        // Each candidate in the cell.
        for (auto index : *cell_list[c]) {
            auto& candidate = candidates[index];
            const auto source = candidate.source;
            const auto base = floors[source].position;
            const unsigned room = layout.owners[source];

            // Heights already taken are skipped.
            if (std::any_of(heights.begin(), heights.end(), [&](float z) {
                    return std::abs(z - base[2]) < .75f;
                })) {
                continue;
            }

            Float3 p{float(candidate.x) * result.step, float(candidate.y) * result.step, base[2]};
            const bool footprint = result.water_footprint && floors[source].swimming_surface
                                   && !floors[source].underwater;
            const auto floor = floors[source].swimming_surface
                                   ? std::optional<Float3>{p}
                                   : supporting_floor(scene, p, settings, 2.f);

            // The candidate must stand on a floor it can reach.
            if (!floor
                || (footprint ? !room_body_path_clear(scene, base, *floor, settings, true)
                              : !result.path_clear(scene, base, *floor, room, settings))) {
                continue;
            }

            // It must fit under its floor's ceiling bound.
            if (!footprint && source < layout.height_bounds.size()
                && (*floor)[2] + 1.25f > layout.height_bounds[source][1] + .01f) {
                continue;
            }

            auto eye = *floor;
            eye[2] += 1.25f;
            const auto wall = footprint ? RoomWallDistance{} : room_wall_distance(scene, eye);

            // Points against a wall are skipped.
            if (wall.distance < .15f) {
                continue;
            }

            heights.push_back((*floor)[2]);
            candidate.node = RoomFieldNode{*floor, wall, room, false, {}};
        }
    });

    // Keep each candidate that made a node.
    for (const auto& candidate : candidates) {
        // Only those with a node.
        if (!candidate.node) {
            continue;
        }

        // Nodes are capped at 256000.
        if (result.nodes.size() == kMaximumSamples) {
            throw std::runtime_error("medial distance field exceeds 256000 samples");
        }

        const auto& node = *candidate.node;

        cells[Cell{node.room, candidate.x, candidate.y}].push_back(
            static_cast<unsigned>(result.nodes.size())
        );
        result.nodes.push_back(node);
    }

    candidates.clear();

    // Wall checks between neighbouring nodes run in parallel; edges are added in the serial order.
    struct Link {
        unsigned a, b, room;
        bool clear;
    };

    std::vector<Link> links;

    // Link the nodes of each cell to nearby cells.
    for (const auto& [key, indices] : cells) {
        const auto [room, x, y] = key;

        // Basin sources can leave a short hole between the real and generated bed lattices.
        // Swim across it only inside known water columns and with a clear body sweep.
        const int reach = result.water_footprint && result.submerged_rooms[room] ? 4 : 1;

        // Each offset on X.
        for (int dx = -reach; dx <= reach; ++dx) {
            // And on Y.
            for (int dy = -reach; dy <= reach; ++dy) {
                // The cell itself is skipped.
                if (!dx && !dy) {
                    continue;
                }

                const auto other = cells.find({room, x + dx, y + dy});

                // Empty cells are skipped.
                if (other == cells.end()) {
                    continue;
                }

                // Each pair of nodes.
                for (auto a : indices) {
                    // Against each node of the other cell.
                    for (auto b : other->second) {
                        // Each pair once, and within two units of height unless submerged.
                        if (b <= a
                            || (!(result.water_footprint && result.submerged_rooms[room])
                                && std::abs(
                                       result.nodes[a].position[2] - result.nodes[b].position[2]
                                   ) > 2)) {
                            continue;
                        }

                        // Near cells link directly; far ones need a connected line.
                        if (reach <= 1
                            || result.connects(
                                result.nodes[a].position, result.nodes[b].position, room
                            )) {
                            links.push_back({a, b, room, false});
                        }
                    }
                }
            }
        }
    }

    parallel_each(links.size(), [&](std::size_t i) {
        auto& link = links[i];
        const auto& a = result.nodes[link.a].position;
        const auto& b = result.nodes[link.b].position;
        link.clear = result.path_clear(scene, a, b, link.room, settings);
    });

    // Add each clear link both ways.
    for (const auto& link : links) {
        // Only clear links.
        if (link.clear) {
            result.nodes[link.a].neighbours.push_back(link.b);
            result.nodes[link.b].neighbours.push_back(link.a);
        }
    }

    // Record each cell's node heights.
    for (const auto& [key, indices] : cells) {
        // Each node.
        for (auto a : indices) {
            result.domain[key].push_back(result.nodes[a].position[2]);
        }
    }

    // With medial roots, drop nodes the roots cannot reach.
    if (layout.medial_roots) {
        std::vector<bool> reached(result.nodes.size());
        std::vector<unsigned> pending;

        const auto visit = [&](unsigned a) {
            // Queue each node once.
            if (!reached[a]) {
                reached[a] = true;
                pending.push_back(a);
            }
        };

        // Start at each root's nearby nodes.
        for (auto source : *layout.medial_roots) {
            const auto p = floors[source].position;
            const unsigned room = layout.owners[source];
            const int x = int(std::round(p[0] / result.step));
            const int y = int(std::round(p[1] / result.step));

            // Each neighbour cell on X.
            for (int dx = -1; dx <= 1; ++dx) {
                // And on Y.
                for (int dy = -1; dy <= 1; ++dy) {
                    const auto found = cells.find({room, x + dx, y + dy});

                    // Empty cells are skipped.
                    if (found == cells.end()) {
                        continue;
                    }

                    // Each node of the cell.
                    for (auto a : found->second) {
                        const auto q = result.nodes[a].position;

                        // Near in height and with a clear path.
                        if (std::abs(q[2] - p[2]) <= .75f
                            && result.path_clear(scene, p, q, room, settings)) {
                            visit(a);
                        }
                    }
                }
            }
        }

        // Flood through the graph.
        for (unsigned i = 0; i < pending.size(); ++i) {
            const unsigned a = pending[i];
            const auto& node = result.nodes[a];

            // Each neighbour.
            for (auto b : node.neighbours) {
                visit(b);
            }

            // A water mask is not an entry point. Cross media only at a nearby, clear
            // shoreline (or waterline), then flood the collision-checked field edges.
            const int x = int(std::round(node.position[0] / result.step));
            const int y = int(std::round(node.position[1] / result.step));

            // Then try the other rooms nearby.
            for (unsigned room = 0; room < layout.rooms.size(); ++room) {
                // Its own room is done.
                if (room == node.room) {
                    continue;
                }

                // Each neighbour cell on X.
                for (int dx = -1; dx <= 1; ++dx) {
                    // And on Y.
                    for (int dy = -1; dy <= 1; ++dy) {
                        const auto found = cells.find({room, x + dx, y + dy});

                        // Empty cells are skipped.
                        if (found == cells.end()) {
                            continue;
                        }

                        // Each node of the cell.
                        for (auto b : found->second) {
                            const auto q = result.nodes[b].position;

                            // Reached nodes are skipped.
                            if (reached[b]) {
                                continue;
                            }

                            const bool swimming =
                                result.swimming_rooms[room] && result.swimming_rooms[node.room];

                            // A large height change is only allowed between swimming states.
                            if (std::abs(q[2] - node.position[2]) > .75f) {
                                // Same-state rooms are skipped.
                                if (!swimming
                                    || result.submerged_rooms[room]
                                           == result.submerged_rooms[node.room]) {
                                    continue;
                                }

                                const unsigned bed_room =
                                    result.submerged_rooms[room] ? room : node.room;
                                const auto bed = result.submerged_rooms[room] ? q : node.position;
                                auto top = result.submerged_rooms[room] ? node.position : q;

                                top[2] -= 1.25f;

                                // Swimming up from a reachable basin bed is valid only inside
                                // its known water column, with the full ascent collision checked.
                                if (top[2] < bed[2] || !result.contains(top, bed_room)
                                    || !result.connects(bed, top, bed_room)) {
                                    continue;
                                }
                            }

                            // The body and the waterline must clear the path.
                            if (room_body_path_clear(scene, node.position, q, settings, swimming)
                                && waterline_path_clear(scene, node.position, q, settings)) {
                                visit(b);
                            }
                        }
                    }
                }
            }
        }

        std::vector<unsigned> remap(result.nodes.size(), ~0u);
        std::vector<RoomFieldNode> kept;
        std::set<Cell> retained;

        // Keep the reached nodes.
        for (unsigned a = 0; a < result.nodes.size(); ++a) {
            // And give each its new index.
            if (reached[a]) {
                remap[a] = unsigned(kept.size());
                kept.push_back(std::move(result.nodes[a]));
                const auto& node = kept.back();

                retained.emplace(
                    node.room,
                    int(std::round(node.position[0] / result.step)),
                    int(std::round(node.position[1] / result.step))
                );
            }
        }

        // Remap the kept edges.
        for (auto& node : kept) {
            // Each neighbour.
            for (auto& b : node.neighbours) {
                b = remap[b];
            }

            std::erase(node.neighbours, ~0u);
        }

        result.nodes = std::move(kept);
        std::erase_if(result.domain, [&](const auto& entry) {
            return !retained.contains(entry.first);
        });
    }

    // For the debug water centreline, clearance is distance to the authored coastline,
    // rather than a cross-section of banks/overhangs at a walking body's height.
    if (result.water_footprint) {
        using Entry = std::pair<float, unsigned>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> pending;
        std::vector<float> distance(result.nodes.size(), INFINITY);

        // Seed the wall distance for open water.
        for (unsigned a = 0; a < result.nodes.size(); ++a) {
            const auto& node = result.nodes[a];

            // Surface nodes with few neighbours sit at an edge.
            if (result.swimming_rooms[node.room] && !result.submerged_rooms[node.room]
                && node.neighbours.size() < 8) {
                distance[a] = result.step * .5f;
                pending.emplace(distance[a], a);
            }
        }

        // Spread the distances through the graph.
        while (!pending.empty()) {
            const auto [value, a] = pending.top();
            pending.pop();

            // Stale entries are skipped.
            if (value != distance[a]) {
                continue;
            }

            // Each neighbour.
            for (auto b : result.nodes[a].neighbours) {
                const auto d = add(result.nodes[a].position, mul(result.nodes[b].position, -1));
                const float next = value + std::sqrt(dot(d, d));

                // Keep a shorter distance.
                if (next < distance[b]) {
                    distance[b] = next;
                    pending.emplace(next, b);
                }
            }
        }

        // Store each finite distance.
        for (unsigned a = 0; a < result.nodes.size(); ++a) {
            // Only reached nodes.
            if (std::isfinite(distance[a])) {
                result.nodes[a].wall.distance = distance[a];
            }
        }
    }

    cells.clear();
    refine_ridges(result, scene, settings);
    compact(result, scene, settings);

    scene.check_error();

    return result;
}
}  // namespace openrac::lighting::bake_detail
