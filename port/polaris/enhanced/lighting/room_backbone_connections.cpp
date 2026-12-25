// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Repair sampled floor gaps across medium tags using real intermediate support.

#include <algorithm>
#include <map>
#include <numeric>
#include <queue>
#include <stdexcept>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/room_backbone.h"

namespace openrac::lighting::bake_detail {
namespace {
bool checked_path(
    const Scene& scene, const std::vector<Float3>& path, const BakeSettings& settings
) {
    // A path needs two points.
    if (path.size() < 2) {
        return false;
    }

    // Each step must be clear both ways.
    for (unsigned i = 1; i < path.size(); ++i) {
        // A blocked step fails.
        if (!room_supported_path_clear(scene, path[i - 1], path[i], settings)
            || !room_supported_path_clear(scene, path[i], path[i - 1], settings)) {
            return false;
        }
    }

    return true;
}

// A short detour can follow uneven ground where the endpoint chord crosses a ledge.
// Every edge still requires actual support and the normal player clearance checks.
class FloorSearch {
public:
    // Searches from `a` to `b`.
    FloorSearch(const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings)
        : m_scene(scene),
          m_a(a),
          m_b(b),
          m_settings(settings) {}

    // Returns the floor path from `a` to `b`, or nothing.
    std::vector<Float3> run() {
        const auto& scene = m_scene;
        const auto a = m_a;
        const auto b = m_b;
        const auto& settings = m_settings;
        auto& nodes = m_nodes;
        auto& costs = m_costs;
        auto& pending = m_pending;

        nodes.push_back({a, 0, 0});

        costs[key(a)] = 0;
        pending.push({distance(a, b), 0});

        // Search outward, up to 4096 nodes.
        while (!pending.empty() && nodes.size() < 4096) {
            const unsigned index = pending.top().second;

            pending.pop();
            const auto current = nodes[index];

            // Stale entries are skipped.
            if (current.cost > costs[key(current.p)]) {
                continue;
            }

            // Within a unit of the end, finish with a clear step.
            if (distance(current.p, b) <= 1 && checked_path(scene, {current.p, b}, settings)) {
                return path_to(index);
            }

            // Try each nearby offset.
            for (int x = -3; x <= 3; ++x) {
                // And on Y.
                for (int y = -3; y <= 3; ++y) {
                    try_offset(current, index, x, y);
                }
            }
        }

        return {};
    }

private:
    // A visited floor point.
    struct Node {
        Float3 p;         // Its position.
        float cost;       // Path length from the start.
        unsigned parent;  // Previous node.
    };

    using Key = std::array<int, 3>;
    using Entry = std::pair<float, unsigned>;

    // Returns the distance from `p` to `q`.
    static float distance(Float3 p, Float3 q) {
        const auto d = add(p, mul(q, -1));

        return std::sqrt(dot(d, d));
    }

    // Returns the quarter-unit cell of `p`, relative to the start.
    [[nodiscard]] Key key(Float3 p) const {
        const auto a = m_a;

        return Key{
            int(std::round((p[0] - a[0]) * 4)),
            int(std::round((p[1] - a[1]) * 4)),
            int(std::round(p[2] * 4))
        };
    }

    // Returns the path from the start through node `index` to the end.
    [[nodiscard]] std::vector<Float3> path_to(unsigned index) const {
        const auto& nodes = m_nodes;

        std::vector<Float3> path{m_b};

        // Walk back to the start.
        for (unsigned i = index;; i = nodes[i].parent) {
            path.push_back(nodes[i].p);

            // Stop at the start.
            if (i == 0) {
                break;
            }
        }

        std::reverse(path.begin(), path.end());

        return path;
    }

    // Returns the supported floor at offset `x`, `y` quarter units from `from`, within two units of
    // the box around the ends and three units of both ends' heights, or nothing.
    [[nodiscard]] std::optional<Float3> offset_floor(Float3 from, int x, int y) const {
        const auto& scene = m_scene;
        const auto a = m_a;
        const auto b = m_b;
        const auto& settings = m_settings;

        auto target = add(from, Float3{float(x) * .25f, float(y) * .25f, 0});

        // Stay within two units of the box around the ends.
        if (target[0] < std::min(a[0], b[0]) - 2 || target[0] > std::max(a[0], b[0]) + 2
            || target[1] < std::min(a[1], b[1]) - 2 || target[1] > std::max(a[1], b[1]) + 2) {
            return std::nullopt;
        }

        target[2] += 2;
        const auto hit = scene.trace(target, {0, 0, -1}, settings.ray_bias, 4);

        // A miss is no floor.
        if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
            return std::nullopt;
        }

        target[2] -= hit.ray.tfar;
        const auto floor = room_floor_position(scene, target, settings);

        // The floor must be within three units of both ends' heights.
        if (!floor || std::abs((*floor)[2] - a[2]) > 3 || std::abs((*floor)[2] - b[2]) > 3) {
            return std::nullopt;
        }

        return floor;
    }

    // Visits the floor at offset `x`, `y` from node `index`, at `current`, when it is a cheaper,
    // clear step.
    void try_offset(const Node& current, unsigned index, int x, int y) {
        const auto& scene = m_scene;
        const auto b = m_b;
        const auto& settings = m_settings;
        auto& nodes = m_nodes;
        auto& costs = m_costs;
        auto& pending = m_pending;

        // Only offsets within three units, not zero.
        if ((!x && !y) || x * x + y * y > 9) {
            return;
        }

        const auto floor = offset_floor(current.p, x, y);

        // Only a supported floor.
        if (!floor) {
            return;
        }

        const float cost = current.cost + distance(current.p, *floor);

        // Paths are capped at 18 units.
        if (cost + distance(*floor, b) > 18) {
            return;
        }

        const auto k = key(*floor);
        const auto found = costs.find(k);

        // Keep only a cheaper visit.
        if (found != costs.end() && found->second <= cost) {
            return;
        }

        // The step must be clear.
        if (!checked_path(scene, {current.p, *floor}, settings)) {
            return;
        }

        costs[k] = cost;
        nodes.push_back({*floor, cost, index});
        pending.push({cost + distance(*floor, b), unsigned(nodes.size() - 1)});
    }

    const Scene& m_scene;            // Collision.
    Float3 m_a;                      // Start.
    Float3 m_b;                      // End.
    const BakeSettings& m_settings;  // Traversal limits.
    std::vector<Node> m_nodes;       // Visited points.
    std::map<Key, float> m_costs;    // Cheapest cost of each cell.
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> m_pending;  // To visit.
};

// Returns a floor path from `a` to `b` that may detour over uneven ground, or nothing.
std::vector<Float3> local_floor_path(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings
) {
    return FloorSearch(scene, a, b, settings).run();
}

// A pair of nearby nodes in different parts.
struct Candidate {
    unsigned a, b;
    float squared;
};

// Joins the parts of the field that a checked floor path connects.
class GapRepair {
public:
    // Repairs `field` through `scene`.
    GapRepair(RoomDistanceField& field, const Scene& scene, const BakeSettings& settings)
        : m_field(field),
          m_scene(scene),
          m_settings(settings),
          m_parent(field.nodes.size()) {
        auto& parent = m_parent;
        const unsigned count = unsigned(field.nodes.size());

        std::iota(parent.begin(), parent.end(), 0u);

        // Join the connected nodes.
        for (unsigned a = 0; a < count; ++a) {
            // Each neighbour.
            for (auto b : field.nodes[a].neighbours) {
                parent[root(b)] = root(a);
            }
        }
    }

    // Returns the pairs of nearby nodes in other parts, nearest first.
    std::vector<Candidate> find_candidates() {
        auto& field = m_field;
        const unsigned count = unsigned(field.nodes.size());

        std::vector<Candidate> candidates;
        constexpr float kRange = 8;
        std::map<Key, std::vector<unsigned>> bins;

        // Find nearby nodes in other parts.
        for (unsigned a = 0; a < count; ++a) {
            const auto& node = field.nodes[a];

            // Surface swimming nodes are skipped.
            if (field.swimming_rooms[node.room] && !field.submerged_rooms[node.room]) {
                continue;
            }

            const auto p = node.position;
            const Key bin{int(std::floor(p[0] / kRange)), int(std::floor(p[1] / kRange))};

            add_nearby_candidates(bins, bin, a, p, candidates);
            bins[bin].push_back(a);
        }

        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            // Nearer pairs first.
            if (a.squared != b.squared) {
                return a.squared < b.squared;
            }
            return std::pair{a.a, a.b} < std::pair{b.a, b.b};
        });

        return candidates;
    }

    // Tries to join the parts of each candidate pair.
    void repair(const std::vector<Candidate>& candidates) {
        auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;
        auto& parent = m_parent;

        std::map<std::pair<unsigned, unsigned>, unsigned> trials;

        // Try each pair.
        for (const auto& candidate : candidates) {
            const auto a = candidate.a;
            const auto b = candidate.b;
            const auto ra = root(a);
            const auto rb = root(b);

            // Pairs already joined are skipped.
            if (ra == rb) {
                continue;
            }

            // At most 32 tries per pair of parts.
            if (trials[{std::min(ra, rb), std::max(ra, rb)}]++ >= 32) {
                continue;
            }

            const auto p = field.nodes[a].position;
            const auto q = field.nodes[b].position;
            auto path = room_floor_path(scene, p, q, settings);

            // A blocked straight path tries a floor path.
            if (!checked_path(scene, path, settings)) {
                path = local_floor_path(scene, p, q, settings);
            }

            // No path, no repair.
            if (path.size() < 2) {
                continue;
            }

            const unsigned room = field.nodes[a].room;

            record_route(path, room);
            connect_path(path, a, b, room);

            parent[rb] = ra;
        }
    }

private:
    // Finds the root of `a`, halving the path.
    unsigned root(unsigned a) {
        auto& parent = m_parent;

        // Find the root.
        while (parent[a] != a) {
            parent[a] = parent[parent[a]];
            a = parent[a];
        }

        return a;
    }

    using Key = std::array<int, 2>;

    // Adds the candidates of node `a`, at `p`, among the nodes of `bins` around `bin`.
    void add_nearby_candidates(
        const std::map<Key, std::vector<unsigned>>& bins,
        const Key& bin,
        unsigned a,
        Float3 p,
        std::vector<Candidate>& candidates
    ) {
        // Each bin on X.
        for (int x = -1; x <= 1; ++x) {
            // And on Y.
            for (int y = -1; y <= 1; ++y) {
                const auto found = bins.find({bin[0] + x, bin[1] + y});

                // Empty bins are skipped.
                if (found == bins.end()) {
                    continue;
                }

                // Each node of the bin.
                add_bin_candidates(a, p, found->second, candidates);
            }
        }
    }

    // Adds each node of `nodes` in another part than node `a`, at `p`, within range and two
    // units of height.
    void add_bin_candidates(
        unsigned a, Float3 p, const std::vector<unsigned>& nodes, std::vector<Candidate>& candidates
    ) {
        constexpr float kRange = 8;
        const auto& field = m_field;

        // Each node.
        for (auto b : nodes) {
            // Nodes in the same part are skipped.
            if (root(a) == root(b)) {
                continue;
            }

            const auto d = add(p, mul(field.nodes[b].position, -1));
            const float squared = dot(d, d);

            // Within range and two units of height.
            if (std::abs(d[2]) <= 2 && squared <= kRange * kRange) {
                candidates.push_back({a, b, squared});
            }
        }
    }

    // The source mask has no columns in this repaired gap. Record the checked route densely enough
    // that smoothing can follow ramps and legal steps too.
    void record_route(const std::vector<Float3>& path, unsigned room) {
        auto& field = m_field;

        // Each step of the path.
        for (unsigned i = 1; i < path.size(); ++i) {
            const auto d = add(path[i], mul(path[i - 1], -1));

            const unsigned steps =
                std::max(1u, unsigned(std::ceil(std::sqrt(dot(d, d)) / (field.step * .25f))));

            // Walk each step of the path.
            for (unsigned j = 0; j <= steps; ++j) {
                const auto p = add(path[i - 1], mul(d, float(j) / float(steps)));

                field
                    .domain[{
                        room, int(std::round(p[0] / field.step)), int(std::round(p[1] / field.step))
                    }]
                    .push_back(p[2]);
            }
        }
    }

    // Adds the inner points of `path` as nodes of `room`, linking `a` through them to `b`.
    void connect_path(const std::vector<Float3>& path, unsigned a, unsigned b, unsigned room) {
        auto& field = m_field;
        const auto& scene = m_scene;

        unsigned previous = a;

        // Add the path's inner points as nodes.
        for (unsigned i = 1; i + 1 < path.size(); ++i) {
            // Nodes are capped at 256000.
            if (field.nodes.size() >= 256000) {
                throw std::runtime_error("backbone floor repair exceeds field sample budget");
            }

            auto eye = path[i];

            eye[2] += 1.25f;
            const auto index = unsigned(field.nodes.size());

            field.nodes.push_back(
                {path[i], room_wall_distance(scene, eye), room, false, {previous}}
            );
            field.nodes[previous].neighbours.push_back(index);
            field
                .domain
                    [{room,
                      int(std::round(path[i][0] / field.step)),
                      int(std::round(path[i][1] / field.step))}]
                .push_back(path[i][2]);
            previous = index;
        }

        field.nodes[previous].neighbours.push_back(b);
        field.nodes[b].neighbours.push_back(previous);
    }

    RoomDistanceField& m_field;      // The field.
    const Scene& m_scene;            // Collision.
    const BakeSettings& m_settings;  // Traversal limits.
    std::vector<unsigned> m_parent;  // Part of each node.
};
}  // namespace

void repair_backbone_floor_gaps(
    RoomDistanceField& field, const Scene& scene, const BakeSettings& settings
) {
    // Only water footprints need repair.
    if (!field.water_footprint) {
        return;
    }

    GapRepair repair(field, scene, settings);

    repair.repair(repair.find_candidates());

    scene.check_error();
}
}  // namespace openrac::lighting::bake_detail
