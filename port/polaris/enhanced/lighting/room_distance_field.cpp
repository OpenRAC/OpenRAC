// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Sparse walkable-layer samples of the unsigned wall distance field.

#include "polaris/enhanced/lighting/room_distance_field.h"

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

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/parallel_each.h"
#include "polaris/enhanced/lighting/room_layout.h"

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

// A candidate ridge point and how good it is.
struct RidgePoint {
    Float3 p;     // The point, at the node's height.
    float score;  // Wall opposition less the squared move.
};

// The best ridge point found for a node so far.
struct RidgeChoice {
    float best = -1;  // Its score; negative for none.
    Float3 selected;  // Its floor.
};

// Locate ridges where opposing nearest-boundary features meet. Project onto their bisector
// to recover subcell centres; world-space support and visibility validate every movement.
class RidgeRefiner {
public:
    // Refines the nodes of `field`.
    RidgeRefiner(RoomDistanceField& field, const Scene& scene, const BakeSettings& settings)
        : m_field(field),
          m_scene(scene),
          m_settings(settings) {
        auto& samples = m_samples;

        samples.reserve(field.nodes.size());

        // Gather each node's nearest wall.
        for (const auto& n : field.nodes) {
            samples.push_back(n.wall);
        }
    }

    // Moves node `index` onto its best ridge point. Each node moves only itself and reads the
    // unmoved samples, so nodes run in parallel.
    void refine(std::size_t index) {
        const auto& field = m_field;
        auto& node = m_field.nodes[index];

        // Swimming rooms keep their nodes.
        if (field.swimming_rooms[node.room]) {
            return;  // Water is an authored support plane; projecting it onto solid floor would sink it.
        }

        auto eye = node.position;

        eye[2] += 1.25f;
        RidgeChoice choice{-1, node.position};

        // Try each pair of neighbours.
        for (auto a : node.neighbours) {
            // Against each later one.
            for (auto b : node.neighbours) {
                // Take the pair's ridge point when it is better.
                try_pair(node, eye, a, b, choice);
            }
        }

        // Move the node to the best point.
        if (choice.best >= 0) {
            node.position = choice.selected;
            node.ridge = true;
        }
    }

private:
    // Projects the node's `eye` onto the bisector of the walls nearest neighbours `a` and `b`;
    // returns the point and its score, or nothing when the walls do not face across a cell.
    [[nodiscard]] std::optional<RidgePoint> project(
        const RoomFieldNode& node, Float3 eye, unsigned a, unsigned b
    ) const {
        const auto& field = m_field;
        const auto& samples = m_samples;

        // Both need a wall.
        if (b <= a || !samples[a].found || !samples[b].found) {
            return std::nullopt;
        }

        const auto va = add(samples[a].closest, mul(eye, -1));
        const auto vb = add(samples[b].closest, mul(eye, -1));
        const float length = std::sqrt(dot(va, va) * dot(vb, vb));

        // Too-short spans are skipped.
        if (length < .01f) {
            return std::nullopt;
        }

        const float opposition = -dot(va, vb) / length;

        // The walls must face each other.
        if (opposition < .3f) {
            return std::nullopt;
        }

        const auto across = add(samples[b].closest, mul(samples[a].closest, -1));

        // The gap must be at least a cell wide.
        if (dot(across, across) < field.step * field.step) {
            return std::nullopt;
        }

        const auto middle = mul(add(samples[a].closest, samples[b].closest), .5f);

        auto p =
            add(eye, mul(across, -dot(add(eye, mul(middle, -1)), across) / dot(across, across)));
        p[2] = node.position[2];
        const auto delta = add(p, mul(node.position, -1));

        // The point must stay within three quarters of a cell.
        if (dot(delta, delta) > .5625f * field.step * field.step) {
            return std::nullopt;
        }

        const float score = opposition - dot(delta, delta) / (field.step * field.step);

        return RidgePoint{p, score};
    }

    // Ridge projection is geometric refinement, not a topology edit. Validate against the
    // current neighbours, including ones already refined, so the later compaction pass cannot
    // sever a corridor by dropping moved edges: true when `floor` connects to each neighbour.
    [[nodiscard]] bool connected_at(const RoomFieldNode& node, Float3 floor) const {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        return std::all_of(node.neighbours.begin(), node.neighbours.end(), [&](unsigned neighbour) {
            const auto p = field.nodes[neighbour].position;
            return field.connects(floor, p, node.room)
                   && field.path_clear(scene, floor, p, node.room, settings)
                   && field.path_clear(scene, p, floor, node.room, settings);
        });
    }

    // Takes the ridge point between neighbours `a` and `b` when it beats `choice` and is a valid
    // floor in the room, no closer to a wall and still connected.
    void try_pair(
        RoomFieldNode& node, Float3 eye, unsigned a, unsigned b, RidgeChoice& choice
    ) const {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;
        const auto point = project(node, eye, a, b);

        // Keep only a better score.
        if (!point || point->score <= choice.best) {
            return;
        }

        const auto p = point->p;

        // The point must be in the room.
        if (!field.contains(p, node.room)) {
            return;
        }

        const auto floor = supporting_floor(scene, p, settings);

        // It must stand on a floor reachable from the node.
        if (!floor || !room_path_clear(scene, node.position, *floor, settings)) {
            return;
        }

        auto query = *floor;

        query[2] += 1.25f;
        const auto wall = room_wall_distance(scene, query);

        // It must not be closer to a wall.
        if (wall.distance + .05f < node.wall.distance) {
            return;
        }

        // It must stay connected.
        if (!connected_at(node, *floor)) {
            return;
        }

        choice.best = point->score;
        choice.selected = *floor;
        node.wall = wall;
    }

    RoomDistanceField& m_field;               // The field.
    const Scene& m_scene;                     // Collision.
    const BakeSettings& m_settings;           // Traversal limits.
    std::vector<RoomWallDistance> m_samples;  // Each node's nearest wall before refinement.
};

// Refines each node of `field` onto its ridge.
void refine_ridges(RoomDistanceField& field, const Scene& scene, const BakeSettings& settings) {
    RidgeRefiner refiner(field, scene, settings);

    // Each node moves only itself, so nodes run in parallel.
    parallel_each(field.nodes.size(), [&](std::size_t index) { refiner.refine(index); });
}

// The checks run from each end, and the body check is not symmetric: keep an edge only when it
// passed from both ends, so a path may walk it either way.
void keep_mutual_edges(std::vector<RoomFieldNode>& nodes) {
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
        const Key key{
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

    keep_mutual_edges(nodes);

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
    for (const float height : {body_height * .5f, body_height}) {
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

// True when the body fits above the floor at `endpoint` moved by `lateral`, and reaches that
// side without a hit.
bool endpoint_clear(
    const Scene& scene, Float3 endpoint, Float3 lateral, const BakeSettings& settings
) {
    const float radius = settings.traversal.player_radius;
    constexpr float kSlope = .65f;
    constexpr float kMargin = .06f;  // Same support slope/contact margin as inference.
    const float rise = radius * std::sqrt(1 - kSlope * kSlope) / kSlope;

    auto foot = add(endpoint, lateral);
    const float length = std::sqrt(dot(lateral, lateral));

    // A real step finds the floor under its far end.
    if (length > .001f) {
        auto start = foot;

        start[2] += rise + kMargin;
        const auto support =
            scene.trace(start, {0, 0, -1}, settings.ray_bias, 2 * rise + 2 * kMargin);

        // Raise the foot to the floor.
        if (support.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
            foot[2] = std::max(foot[2], start[2] - support.ray.tfar);
        }
    }

    foot[2] += kMargin;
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

    // Endpoint clearance must not depend on the direction of the next edge. In particular,
    // a wall parallel to a short escape edge must still block a root inside player radius.
    for (auto endpoint : {a, b}) {
        // Check each side of the endpoint.
        for (const Float3 lateral :
             {Float3{radius, 0, 0}, {-radius, 0, 0}, {0, radius, 0}, {0, -radius, 0}}) {
            // One blocked side fails.
            if (!endpoint_clear(scene, endpoint, lateral, settings)) {
                return false;
            }
        }
    }

    // Walk three lanes across the body's width.
    for (const float offset : {-radius, 0.f, radius}) {
        const auto from = add(a, mul(side, offset));
        const auto to = add(b, mul(side, offset));

        // Both endpoints of the lane.
        for (auto endpoint : {a, b}) {
            // One blocked endpoint fails.
            if (!endpoint_clear(scene, endpoint, mul(side, offset), settings)) {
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
    for (const float offset :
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
    const float x = position[0] / step;
    const float y = position[1] / step;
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
    for (const float height : {1.25f, 2.5f}) {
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
    for (const float offset :
         {-settings.traversal.player_radius, 0.f, settings.traversal.player_radius}) {
        const auto from = add(a, mul(side, offset));
        const auto to = add(b, mul(side, offset));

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

// True when both ends stand within 0.1 units of a floor, the raised body path is clear and each
// of seven points along it has support below and room to rise to it.
bool ledge_step_clear(const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings) {
    // Otherwise both ends must stand on floor.
    for (auto p : {a, b}) {
        const auto floor = supporting_floor(scene, p, settings);

        // Within 0.1 units of it.
        if (!floor || std::abs((*floor)[2] - p[2]) > .1f) {
            return false;
        }
    }

    auto high_a = a;
    auto high_b = b;
    constexpr float kSlope = .65f;

    const float contact = std::max(
        .2f, .06f + settings.traversal.player_radius * std::sqrt(1 - kSlope * kSlope) / kSlope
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

    return ledge_step_clear(scene, a, b, settings);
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
        auto immersed_a = a;
        auto immersed_b = b;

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

namespace {
// A sample point of one cell and, once accepted, its node. A candidate is skipped only for an
// earlier node of its own cell, so cells are independent: each walks its candidates in the
// original order, and the accepted nodes are then numbered in that order, exactly as one serial
// pass would.
struct Candidate {
    unsigned source;
    int x, y;
    std::optional<RoomFieldNode> node;  // set when accepted
};

// A possible edge, and whether its path is clear.
struct Link {
    unsigned a, b, room;
    bool clear;
};

// The nodes the medial roots reach, and those still to flood from.
struct RootReach {
    std::vector<bool> reached;      // Reached nodes.
    std::vector<unsigned> pending;  // Reached nodes in order.

    // Queues node `a` once.
    void visit(unsigned a) {
        // Queue each node once.
        if (!reached[a]) {
            reached[a] = true;
            pending.push_back(a);
        }
    }
};

// Builds the distance field's nodes and edges over the floors.
class FieldBuilder {
public:
    // Builds into `result`.
    FieldBuilder(
        const Scene& scene,
        std::span<const EnvironmentFloorSample> floors,
        const RoomLayout& layout,
        const BakeSettings& settings,
        RoomDistanceField& result
    )
        : m_scene(scene),
          m_floors(floors),
          m_layout(layout),
          m_settings(settings),
          m_result(result) {}

    // Marks each room's swimming state.
    void mark_rooms() {
        const auto& floors = m_floors;
        const auto& layout = m_layout;
        auto& result = m_result;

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
    }

    // Spread each floor over the cells within its radius.
    void add_candidates() {
        const auto& floors = m_floors;
        const auto& result = m_result;
        const float radius = result.step;

        // Each floor.
        for (unsigned source = 0; source < floors.size(); ++source) {
            const auto base = floors[source].position;

            // Each cell on X.
            for (int x = int(std::ceil((base[0] - radius) / result.step));
                 x <= int(std::floor((base[0] + radius) / result.step));
                 ++x) {
                // And on Y.
                for (int y = int(std::ceil((base[1] - radius) / result.step));
                     y <= int(std::floor((base[1] + radius) / result.step));
                     ++y) {
                    add_candidate(source, x, y);
                }
            }
        }
    }

    // Accepts the candidates of each cell, in parallel.
    void accept_candidates() {
        std::vector<const std::vector<std::size_t>*> cell_list;

        cell_list.reserve(m_cell_candidates.size());

        // List the cells.
        for (const auto& [key, list] : m_cell_candidates) {
            cell_list.push_back(&list);
        }

        parallel_each(cell_list.size(), [&](std::size_t c) { accept_cell(*cell_list[c]); });
    }

    // Numbers the accepted nodes in candidate order.
    void number_nodes() {
        auto& result = m_result;
        auto& cells = m_cells;
        auto& candidates = m_candidates;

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
    }

    // Wall checks between neighbouring nodes run in parallel; edges are added in the serial order.
    void link_nodes() {
        auto& result = m_result;
        const auto& scene = m_scene;
        const auto& settings = m_settings;
        const auto& cells = m_cells;
        std::vector<Link> links;

        // Link the nodes of each cell to nearby cells.
        for (const auto& [key, indices] : m_cells) {
            link_cell(key, indices, links);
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
    }

    // With medial roots, drop nodes the roots cannot reach.
    void keep_reachable(const std::vector<unsigned>& roots) {
        auto& result = m_result;
        RootReach reach{std::vector<bool>(result.nodes.size()), {}};

        seed_roots(reach, roots);

        // Flood through the graph.
        for (unsigned i = 0; i < reach.pending.size(); ++i) {
            const unsigned a = reach.pending[i];
            const auto& node = result.nodes[a];

            // Each neighbour.
            for (auto b : node.neighbours) {
                reach.visit(b);
            }

            reach_other_rooms(reach, a);
        }

        drop_unreached(reach.reached);
    }

    // For the debug water centreline, clearance is distance to the authored coastline, rather
    // than a cross-section of banks/overhangs at a walking body's height.
    void water_clearance() {
        auto& result = m_result;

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

    // Drops the cell map.
    void clear_cells() { m_cells.clear(); }

private:
    // Adds the candidate of floor `source` in cell `x`, `y`, and the cell's water heights.
    void add_candidate(unsigned source, int x, int y) {
        const auto& floors = m_floors;
        auto& result = m_result;
        auto& candidates = m_candidates;
        auto& cell_candidates = m_cell_candidates;
        const auto base = floors[source].position;
        const unsigned room = m_layout.owners[source];

        const auto key = Cell{room, x, y};

        // Surface swimmers add their own height.
        if (result.water_footprint && floors[source].swimming_surface
            && !floors[source].underwater) {
            result.domain[key].push_back(base[2]);
        }

        const auto& water = floors[source].water_height;

        // Underwater floors fill the column up to the water.
        if (result.water_footprint && floors[source].underwater && water) {
            const float top = std::min(base[2] + 64.f, *water - 1.25f);

            // One height per step.
            for (float z = base[2]; z <= top; z += result.step) {
                result.domain[key].push_back(z);
            }
        }

        cell_candidates[key].push_back(candidates.size());
        candidates.push_back({source, x, y, {}});
    }

    // Returns the node of candidate `candidate` when it stands on a reachable floor under its
    // ceiling bound, away from walls.
    [[nodiscard]] std::optional<RoomFieldNode> make_node(const Candidate& candidate) const {
        const auto& floors = m_floors;
        const auto& layout = m_layout;
        const auto& scene = m_scene;
        const auto& settings = m_settings;
        const auto& result = m_result;
        const auto source = candidate.source;
        const auto base = floors[source].position;
        const unsigned room = layout.owners[source];

        Float3 p{float(candidate.x) * result.step, float(candidate.y) * result.step, base[2]};

        const bool footprint =
            result.water_footprint && floors[source].swimming_surface && !floors[source].underwater;
        const auto floor = floors[source].swimming_surface
                               ? std::optional<Float3>{p}
                               : supporting_floor(scene, p, settings, 2.f);

        // The candidate must stand on a floor it can reach.
        if (!floor
            || (footprint ? !room_body_path_clear(scene, base, *floor, settings, true)
                          : !result.path_clear(scene, base, *floor, room, settings))) {
            return std::nullopt;
        }

        // It must fit under its floor's ceiling bound.
        if (!footprint && source < layout.height_bounds.size()
            && (*floor)[2] + 1.25f > layout.height_bounds[source][1] + .01f) {
            return std::nullopt;
        }

        auto eye = *floor;

        eye[2] += 1.25f;
        const auto wall = footprint ? RoomWallDistance{} : room_wall_distance(scene, eye);

        // Points against a wall are skipped.
        if (wall.distance < .15f) {
            return std::nullopt;
        }

        return RoomFieldNode{*floor, wall, room, false, {}};
    }

    // Accepts each candidate of cell list `list` not at a height already taken.
    void accept_cell(const std::vector<std::size_t>& list) {
        const auto& floors = m_floors;
        auto& candidates = m_candidates;

        std::vector<float> heights;  // accepted floor heights in this cell

        // Each candidate in the cell.
        for (auto index : list) {
            auto& candidate = candidates[index];
            const auto source = candidate.source;
            const auto base = floors[source].position;

            // Heights already taken are skipped.
            if (std::any_of(heights.begin(), heights.end(), [&](float z) {
                    return std::abs(z - base[2]) < .75f;
                })) {
                continue;
            }

            auto node = make_node(candidate);

            // Points without a node are skipped.
            if (!node) {
                continue;
            }

            heights.push_back(node->position[2]);
            candidate.node = std::move(node);
        }
    }

    // Adds the links of the nodes `indices` of cell `key` to the nodes of nearby cells.
    void link_cell(
        const Cell& key, const std::vector<unsigned>& indices, std::vector<Link>& links
    ) const {
        const auto& result = m_result;
        const auto& cells = m_cells;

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

                link_pairs(indices, other->second, room, reach, links);
            }
        }
    }

    // Adds the links between nodes `indices` and `others` of `room`.
    void link_pairs(
        const std::vector<unsigned>& indices,
        const std::vector<unsigned>& others,
        unsigned room,
        int reach,
        std::vector<Link>& links
    ) const {
        const auto& result = m_result;

        // Each pair of nodes.
        for (auto a : indices) {
            // Against each node of the other cell.
            for (auto b : others) {
                // Each pair once, and within two units of height unless submerged.
                if (b <= a
                    || (!(result.water_footprint && result.submerged_rooms[room])
                        && std::abs(result.nodes[a].position[2] - result.nodes[b].position[2])
                               > 2)) {
                    continue;
                }

                // Near cells link directly; far ones need a connected line.
                if (reach <= 1
                    || result.connects(result.nodes[a].position, result.nodes[b].position, room)) {
                    links.push_back({a, b, room, false});
                }
            }
        }
    }

    // Calls `visit` with each node of `room` in the cells around `x`, `y`, in cell order.
    template <class Visit>
    void each_nearby_node(unsigned room, int x, int y, const Visit& visit) const {
        const auto& cells = m_cells;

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
                    visit(a);
                }
            }
        }
    }

    // Visits the nodes of `room` near `p`, near in height and with a clear path.
    void visit_near(RootReach& reach, Float3 p, unsigned room) {
        const auto& result = m_result;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        const int x = int(std::round(p[0] / result.step));
        const int y = int(std::round(p[1] / result.step));

        each_nearby_node(room, x, y, [&](unsigned a) {
            const auto q = result.nodes[a].position;

            // Near in height and with a clear path.
            if (std::abs(q[2] - p[2]) <= .75f && result.path_clear(scene, p, q, room, settings)) {
                reach.visit(a);
            }
        });
    }

    // Start at each root's nearby nodes.
    void seed_roots(RootReach& reach, const std::vector<unsigned>& roots) {
        // Each root.
        for (auto source : roots) {
            visit_near(reach, m_floors[source].position, m_layout.owners[source]);
        }
    }

    // True when a swimmer can cross from `node` to node `b`, at `q`, of `room`: a large height
    // change is only allowed between swimming states, and the body and the waterline must clear
    // the path.
    [[nodiscard]] bool can_cross(const RoomFieldNode& node, unsigned room, Float3 q) const {
        const auto& result = m_result;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        const bool swimming = result.swimming_rooms[room] && result.swimming_rooms[node.room];

        // A large height change is only allowed between swimming states.
        if (std::abs(q[2] - node.position[2]) > .75f) {
            // Same-state rooms are skipped.
            if (!swimming || result.submerged_rooms[room] == result.submerged_rooms[node.room]) {
                return false;
            }

            const unsigned bed_room = result.submerged_rooms[room] ? room : node.room;
            const auto bed = result.submerged_rooms[room] ? q : node.position;
            auto top = result.submerged_rooms[room] ? node.position : q;

            top[2] -= 1.25f;

            // Swimming up from a reachable basin bed is valid only inside
            // its known water column, with the full ascent collision checked.
            if (top[2] < bed[2] || !result.contains(top, bed_room)
                || !result.connects(bed, top, bed_room)) {
                return false;
            }
        }

        // The body and the waterline must clear the path.
        return room_body_path_clear(scene, node.position, q, settings, swimming)
               && waterline_path_clear(scene, node.position, q, settings);
    }

    // Visits each unreached node of `room` in the cells around `x`, `y` that `node` can cross to.
    void cross_to_room(RootReach& reach, const RoomFieldNode& node, unsigned room, int x, int y) {
        const auto& result = m_result;

        each_nearby_node(room, x, y, [&](unsigned b) {
            // Reached nodes are skipped; others need a crossing.
            if (!reach.reached[b] && can_cross(node, room, result.nodes[b].position)) {
                reach.visit(b);
            }
        });
    }

    // A water mask is not an entry point. Cross media only at a nearby, clear shoreline (or
    // waterline), then flood the collision-checked field edges.
    void reach_other_rooms(RootReach& reach, unsigned a) {
        const auto& result = m_result;
        const auto& node = result.nodes[a];

        const int x = int(std::round(node.position[0] / result.step));
        const int y = int(std::round(node.position[1] / result.step));

        // Then try the other rooms nearby.
        for (unsigned room = 0; room < m_layout.rooms.size(); ++room) {
            // Its own room is done.
            if (room == node.room) {
                continue;
            }

            cross_to_room(reach, node, room, x, y);
        }
    }

    // Keeps only the reached nodes, renumbering their edges and dropping unused cells.
    void drop_unreached(const std::vector<bool>& reached) {
        auto& result = m_result;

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

    const Scene& m_scene;                                        // Collision.
    std::span<const EnvironmentFloorSample> m_floors;            // Source floors.
    const RoomLayout& m_layout;                                  // Rooms of the floors.
    const BakeSettings& m_settings;                              // Traversal limits.
    RoomDistanceField& m_result;                                 // The field.
    std::map<Cell, std::vector<unsigned>> m_cells;               // Nodes of each cell.
    std::vector<Candidate> m_candidates;                         // Sample points.
    std::map<Cell, std::vector<std::size_t>> m_cell_candidates;  // Sample points of each cell.
};
}  // namespace

RoomDistanceField room_distance_field(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const RoomLayout& layout,
    const BakeSettings& settings
) {
    RoomDistanceField result;

    FieldBuilder builder(scene, floors, layout, settings, result);

    builder.mark_rooms();

    result.step = cell_size(floors);
    builder.add_candidates();
    builder.accept_candidates();
    builder.number_nodes();
    builder.link_nodes();

    // With medial roots, drop nodes the roots cannot reach.
    if (layout.medial_roots) {
        builder.keep_reachable(*layout.medial_roots);
    }

    // For the debug water centreline, clearance is distance to the authored coastline,
    // rather than a cross-section of banks/overhangs at a walking body's height.
    if (result.water_footprint) {
        builder.water_clearance();
    }

    builder.clear_cells();

    refine_ridges(result, scene, settings);
    compact(result, scene, settings);

    scene.check_error();

    return result;
}
}  // namespace openrac::lighting::bake_detail
