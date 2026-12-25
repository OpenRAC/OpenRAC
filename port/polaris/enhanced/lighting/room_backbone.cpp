// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Condense reachable clearance space into area centres and distinct entrance routes.

#include "polaris/enhanced/lighting/room_backbone.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <queue>
#include <set>

#include "polaris/enhanced/lighting/bake_math.h"

namespace openrac::lighting::bake_detail {
namespace {
constexpr unsigned kMissing = ~0u;
using Edge = std::array<unsigned, 2>;
using Graph = std::vector<std::vector<unsigned>>;
using Entry = std::pair<float, unsigned>;
using Queue = std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>>;

float distance(Float3 a, Float3 b) {
    const auto d = add(a, mul(b, -1));

    return std::sqrt(dot(d, d));
}

float width(const RoomDistanceField& field, unsigned a) {
    return std::clamp(field.nodes[a].wall.distance, .25f, 32.f);
}

float weight(const RoomDistanceField& field, unsigned a, unsigned b) {
    const float w = std::min(width(field, a), width(field, b));

    return std::max(.001f, distance(field.nodes[a].position, field.nodes[b].position))
           * (1 + 4 / (w * w)) * (field.nodes[a].ridge && field.nodes[b].ridge ? .65f : 1.f);
}

struct Components {
    std::vector<unsigned> parent;

    explicit Components(unsigned n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }

    unsigned root(unsigned a) {
        // Find the root, halving the path.
        while (parent[a] != a) {
            parent[a] = parent[parent[a]];
            a = parent[a];
        }

        return a;
    }

    void join(unsigned a, unsigned b) { parent[root(b)] = root(a); }
};

// Leave the water vertically before crossing the bank. Sweeping the submerged feet
// diagonally to land strikes the riser even when the bank is a legal, clear step.
bool shore_step_clear(
    const Scene& scene, Float3 land, Float3 water, Float3 immersed, const BakeSettings& settings
) {
    // The land must sit above the water, by at most two units.
    if (land[2] <= water[2] || land[2] - water[2] > 2) {
        return false;
    }

    auto raised = water;

    raised[2] = land[2];
    return room_body_path_clear(scene, immersed, raised, settings, true)
           && room_body_path_clear(scene, raised, immersed, settings, true)
           && room_body_path_clear(scene, raised, land, settings)
           && room_body_path_clear(scene, land, raised, settings);
}

// The field's graph with links rejoined across the reflection medium.
class RoutingGraph {
public:
    // Starts from the field's edges.
    RoutingGraph(const RoomDistanceField& field, const Scene& scene, const BakeSettings& settings)
        : m_field(field),
          m_scene(scene),
          m_settings(settings) {
        // Start from the field's edges.
        for (const auto& node : field.nodes) {
            m_graph.push_back(node.neighbours);
        }
    }

    // The reflection medium is not a physical room boundary. Rejoin supported floor at shorelines
    // and short basin sampling seams before choosing hubs or entrances.
    void link_across_water() {
        auto& graph = m_graph;

        // Join the connected nodes.
        for (unsigned a = 0; a < graph.size(); ++a) {
            // Each edge.
            for (auto b : graph[a]) {
                m_components.join(a, b);
            }
        }

        // Add links between nearby nodes across water.
        for (unsigned a = 0; a < graph.size(); ++a) {
            const auto p = m_field.nodes[a].position;

            const std::array<int, 2> bin{
                int(std::floor(p[0] / kRange)), int(std::floor(p[1] / kRange))
            };

            link_nearby(a, bin);
            m_bins[bin].push_back(a);
        }
    }

    // Sorts each node's edges.
    void sort_edges() {
        // Sort each node's edges.
        for (auto& row : m_graph) {
            std::sort(row.begin(), row.end());
            row.erase(std::unique(row.begin(), row.end()), row.end());
        }
    }

    // Returns the graph.
    Graph take() { return std::move(m_graph); }

private:
    static constexpr float kRange = 4;  // Bin size and the reach of a submerged entry.

    // True when `room` is surface water.
    [[nodiscard]] bool top_water(unsigned room) const {
        return m_field.swimming_rooms[room] && !m_field.submerged_rooms[room];
    }

    // Only the supported tunnel approach can precede the water. Do not bridge a dry hole between
    // disconnected pools or between storeys: true when the path from `dry` to `submerged` stays on
    // floor and then enters `room` below `surface`.
    [[nodiscard]] bool wet_approach(
        Float3 dry, Float3 submerged, unsigned room, float surface
    ) const {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        const auto delta = add(submerged, mul(dry, -1));

        const unsigned steps = std::max(1u, unsigned(std::ceil(distance(dry, submerged) / .25f)));
        bool continuous = true;
        bool entered = false;

        // Walk the path in steps.
        for (unsigned i = 0; i <= steps; ++i) {
            const auto p = add(dry, mul(delta, float(i) / float(steps)));

            // Note when the path enters the water.
            if (field.contains({p[0], p[1], surface}, room)) {
                entered = true;
                continue;
            }

            // Only the supported tunnel approach can precede the water. Do not
            // bridge a dry hole between disconnected pools or between storeys.
            const auto floor = room_floor_position(scene, p, settings);

            // The path must stay on floor before it enters.
            if (entered || !floor || std::abs((*floor)[2] - p[2]) > .75f) {
                continuous = false;
                break;
            }
        }

        // A path that stays on floor and enters the water is clear.
        return continuous && entered;
    }

    // A dry-tagged tunnel can open below a pool's surface. Its basin floor need not be within
    // walking-step height; require a clear swimmer and a continuous wet approach.
    [[nodiscard]] bool submerged_entry_clear(Float3 dry, Float3 submerged) const {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        // The body must fit both ways.
        if (!room_body_path_clear(scene, dry, submerged, settings)
            || !room_body_path_clear(scene, submerged, dry, settings)) {
            return false;
        }

        // Look for a surface room above the path.
        for (unsigned room = 0; room < field.swimming_rooms.size(); ++room) {
            // Only surface swimming rooms.
            if (!field.swimming_rooms[room] || field.submerged_rooms[room]) {
                continue;
            }

            const auto cell = field.domain.find(
                {room,
                 int(std::round(submerged[0] / field.step)),
                 int(std::round(submerged[1] / field.step))}
            );

            // Cells without water are skipped.
            if (cell == field.domain.end()) {
                continue;
            }

            // Each water height in the cell.
            for (const float surface : cell->second) {
                // The surface must be a body height above both ends.
                if (surface
                    < std::max(dry[2], submerged[2]) + settings.traversal.player_height + .06f) {
                    continue;
                }

                // A path that stays on floor and enters the water is clear.
                if (wet_approach(dry, submerged, room, surface)) {
                    return true;
                }
            }
        }

        return false;
    }

    // True when the walk from `land` to `water` stays in the water or on floors within 0.75 units.
    [[nodiscard]] bool shore_supported(
        const RoomFieldNode& water, const RoomFieldNode& land
    ) const {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        const auto d = add(water.position, mul(land.position, -1));

        const unsigned steps = std::max(1u, unsigned(std::ceil(std::hypot(d[0], d[1]) / .5f)));

        // Walk from the land to the water.
        for (unsigned i = 0; i <= steps; ++i) {
            const auto point = add(land.position, mul(d, float(i) / float(steps)));

            // Points in the water need no floor.
            if (field.contains({point[0], point[1], water.position[2]}, water.room)) {
                continue;
            }

            const auto floor = room_floor_position(scene, point, settings);

            // Points on land need a floor within 0.75 units.
            if (!floor || std::abs((*floor)[2] - point[2]) > .75f) {
                return false;
            }
        }

        return true;
    }

    // A shore link between surface water and land: true when the land is dry, near the water's
    // height, supported, and the body reaches the water.
    [[nodiscard]] bool shore_link(const RoomFieldNode& node, const RoomFieldNode& other) const {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;

        const auto& water = top_water(node.room) ? node : other;
        const auto& land = top_water(node.room) ? other : node;

        // The land must be dry and between half a unit below and two above the
        // water.
        if (field.submerged_rooms[land.room] || land.position[2] < water.position[2] - .5f
            || land.position[2] > water.position[2] + 2) {
            return false;
        }

        const bool supported = shore_supported(water, land);

        auto immersed = water.position;

        immersed[2] -= std::min(
            settings.traversal.player_height * .25f, settings.traversal.minimum_swim_depth - .06f
        );

        // The land must be supported and the body must reach the water.
        if (!supported || !room_supported_path_clear(scene, land.position, land.position, settings)
            || !room_body_path_clear(scene, land.position, water.position, settings, true)
            || (!room_body_path_clear(scene, land.position, immersed, settings, true)
                && !shore_step_clear(scene, land.position, water.position, immersed, settings))) {
            return false;
        }

        return true;
    }

    // True when nodes `a` and `b` should be linked.
    bool should_link(unsigned a, unsigned b) {
        const auto& field = m_field;
        const auto& scene = m_scene;
        const auto& settings = m_settings;
        auto& components = m_components;
        const auto& node = field.nodes[a];
        const auto p = node.position;

        const auto& other = field.nodes[b];

        // Two surface-water nodes are not linked here.
        if (top_water(node.room) && top_water(other.room)) {
            return false;
        }

        // Nodes already connected in one room are skipped.
        if (node.room == other.room && components.root(a) == components.root(b)) {
            return false;
        }

        const auto q = other.position;

        // A dry room meets a submerged one through a clear entry.
        if (!top_water(node.room) && !top_water(other.room)
            && field.submerged_rooms[node.room] != field.submerged_rooms[other.room]) {
            const auto dry = field.submerged_rooms[node.room] ? q : p;
            const auto wet = field.submerged_rooms[node.room] ? p : q;

            // Close enough and clear.
            if (distance(p, q) <= kRange && submerged_entry_clear(dry, wet)) {
                return true;
            }
        }

        // Other links are short and within two units of height.
        if (std::abs(p[2] - q[2]) > 2 || distance(p, q) > 2.5f) {
            return false;
        }

        // A shore link between surface water and land.
        if (top_water(node.room) || top_water(other.room)) {
            return shore_link(node, other);
        }

        // A link inside one room must be connected both ways.
        if (node.room == other.room
            && (!field.connects(p, q, node.room) || !field.connects(q, p, node.room))) {
            return false;
        }

        // And clear both ways.
        if (!room_supported_path_clear(scene, p, q, settings)
            || !room_supported_path_clear(scene, q, p, settings)) {
            return false;
        }

        return true;
    }

    // Links node `a` to each node of `nodes` it should link to.
    void link_bin(unsigned a, const std::vector<unsigned>& nodes) {
        // Each node of the bin.
        for (auto b : nodes) {
            // Linked both ways.
            if (should_link(a, b)) {
                m_graph[a].push_back(b);
                m_graph[b].push_back(a);
            }
        }
    }

    // Links node `a` to the nodes binned around `bin`.
    void link_nearby(unsigned a, std::array<int, 2> bin) {
        // Each bin on X.
        for (int x = -1; x <= 1; ++x) {
            // And on Y.
            for (int y = -1; y <= 1; ++y) {
                const auto found = m_bins.find({bin[0] + x, bin[1] + y});

                // Empty bins are skipped.
                if (found == m_bins.end()) {
                    continue;
                }

                link_bin(a, found->second);
            }
        }
    }

    const RoomDistanceField& m_field;                            // The field.
    const Scene& m_scene;                                        // Collision.
    const BakeSettings& m_settings;                              // Traversal limits.
    Graph m_graph;                                               // The links.
    Components m_components{unsigned(m_field.nodes.size())};     // Connected nodes.
    std::map<std::array<int, 2>, std::vector<unsigned>> m_bins;  // Nodes linked so far, by bin.
};

Graph routing_graph(
    const RoomDistanceField& field, const Scene& scene, const BakeSettings& settings
) {
    RoutingGraph graph(field, scene, settings);

    // Without water footprints the field's edges are enough.
    if (!field.water_footprint) {
        return graph.take();
    }

    graph.link_across_water();
    graph.sort_edges();

    return graph.take();
}

// A broad two-dimensional core is a room. A thin straight, curved or ring-shaped core
// remains a passage: covariance trace measures its spread without assuming a straight axis.
float compactness(const RoomDistanceField& field, std::span<const unsigned> nodes) {
    // No nodes, no compactness.
    if (nodes.empty()) {
        return 0;
    }

    Float3 mean{};

    // Sum the positions.
    for (auto a : nodes) {
        mean = add(mean, field.nodes[a].position);
    }

    mean = mul(mean, 1.f / float(nodes.size()));
    float spread = 0;

    // Sum the spread.
    for (auto a : nodes) {
        const auto d = add(field.nodes[a].position, mul(mean, -1));

        spread += dot(d, d);
    }

    spread /= float(nodes.size());
    return float(nodes.size()) * field.step * field.step
           / std::max(field.step * field.step, 3.14159265f * spread);
}

unsigned centre(const RoomDistanceField& field, std::span<const unsigned> nodes) {
    Float3 mean{};

    // Sum the positions.
    for (auto a : nodes) {
        mean = add(mean, field.nodes[a].position);
    }

    mean = mul(mean, 1.f / float(nodes.size()));
    unsigned selected = nodes.front();
    float best = -INFINITY;

    // Score each node by width and nearness to the mean.
    for (auto a : nodes) {
        const float score = width(field, a) - .1f * distance(field.nodes[a].position, mean);

        // Keep the best.
        if (score > best) {
            best = score;
            selected = a;
        }
    }

    return selected;
}

void expand_distance(
    const RoomDistanceField& field, const Graph& graph, Queue& pending, std::vector<float>& costs
) {
    // Spread the costs through the graph.
    while (!pending.empty()) {
        const auto [value, a] = pending.top();
        pending.pop();

        // Stale entries are skipped.
        if (value != costs[a]) {
            continue;
        }

        // Each neighbour.
        for (auto b : graph[a]) {
            const float next = value + distance(field.nodes[a].position, field.nodes[b].position);

            // Keep a lower cost.
            if (next < costs[b]) {
                costs[b] = next;
                pending.emplace(next, b);
            }
        }
    }
}

// Picks the area centres of each component: broad cores, far tips and short tunnel ends.
class HubFinder {
public:
    // Finds hubs over `graph` of `field`.
    HubFinder(const RoomDistanceField& field, const Graph& graph)
        : m_field(field),
          m_graph(graph),
          m_completed(graph.size()),
          m_core_seen(graph.size()),
          m_reach(graph.size(), INFINITY) {}

    // Adds the hubs of the component of `first`, unless already done.
    void add_component(unsigned first) {
        const auto& field = m_field;
        const auto& graph = m_graph;
        auto& hubs = m_hubs;
        auto& reach = m_reach;

        // Nodes already done are skipped.
        if (m_completed[first]) {
            return;
        }

        float peak = 0;
        const auto component = flood_component(first, peak);
        const auto first_hub = hubs.size();

        const float threshold = std::min(4.f, std::max(.75f, .6f * peak));
        Queue pending;
        const bool broad = add_cores(component, threshold, pending);

        // A component without a broad core gets one centre.
        if (!broad) {
            const unsigned hub = centre(field, component);

            hubs.push_back(hub);

            // A compact one needs nothing more.
            if (compactness(field, component) >= 1.3f) {
                return;  // One isolated open area.
            }

            reach[hub] = 0;
            pending.emplace(0, hub);
        }

        expand_distance(field, graph, pending, reach);
        add_tips(component, threshold, pending);

        // Short tunnels can be narrower than an open area yet shorter than the normal
        // destination spacing. Preserve their centred geodesic diameter, not wall spokes.
        if (!broad && hubs.size() == first_hub + 1) {
            add_span(component, threshold, first_hub, pending);
        }
    }

    // Returns the hubs.
    std::vector<unsigned> take() { return std::move(m_hubs); }

private:
    // Floods the component of `first`, marking it completed; sets `peak` to its widest node.
    std::vector<unsigned> flood_component(unsigned first, float& peak) {
        const auto& field = m_field;
        const auto& graph = m_graph;
        auto& completed = m_completed;

        std::vector<unsigned> component{first};

        completed[first] = true;

        // Flood the component.
        for (unsigned i = 0; i < component.size(); ++i) {
            const auto a = component[i];

            peak = std::max(peak, width(field, a));

            // Each neighbour.
            for (auto b : graph[a]) {
                // Queue it once.
                if (!completed[b]) {
                    completed[b] = true;
                    component.push_back(b);
                }
            }
        }

        return component;
    }

    // Floods the core of nodes at least `threshold` wide around `root`, marking them seen.
    std::vector<unsigned> flood_core(unsigned root, float threshold) {
        const auto& field = m_field;
        const auto& graph = m_graph;
        auto& core_seen = m_core_seen;

        std::vector<unsigned> core{root};

        core_seen[root] = true;

        // Flood the core.
        for (unsigned i = 0; i < core.size(); ++i) {
            // Each neighbour.
            for (auto b : graph[core[i]]) {
                // Only wide, unseen nodes.
                if (!core_seen[b] && width(field, b) >= threshold) {
                    core_seen[b] = true;
                    core.push_back(b);
                }
            }
        }

        return core;
    }

    // Adds a hub at each broad, compact core of `component`, seeding `pending` from the core.
    // Returns true when the component has one.
    bool add_cores(const std::vector<unsigned>& component, float threshold, Queue& pending) {
        const auto& field = m_field;
        auto& hubs = m_hubs;
        auto& reach = m_reach;
        bool broad = false;

        // Find wide cores in the component.
        for (auto root : component) {
            // Seen or narrow nodes are skipped.
            if (m_core_seen[root] || width(field, root) < threshold) {
                continue;
            }

            const auto core = flood_core(root, threshold);

            // Small or stretched cores are skipped.
            if (float(core.size()) * field.step * field.step
                    < std::max(36.f, 6 * threshold * threshold)
                || compactness(field, core) < .65f) {
                continue;
            }

            broad = true;
            hubs.push_back(centre(field, core));

            // The whole open core is served by its one centre. Boundary margins are
            // not uncovered destinations and must never grow spokes towards the coast.
            for (auto a : core) {
                reach[a] = 0;
                pending.emplace(0, a);
            }
        }

        return broad;
    }

    // True when node `a` is wide enough and on a ridge or as wide as its neighbours.
    [[nodiscard]] bool central_candidate(unsigned a, float threshold) const {
        const auto& field = m_field;
        const auto& graph = m_graph;
        const float w = width(field, a);

        return w >= std::max(.5f, threshold * .4f)
               && (field.nodes[a].ridge
                   || std::none_of(graph[a].begin(), graph[a].end(), [&](auto b) {
                          return width(field, b) > w + .35f * field.step;
                      }));
    }

    // Returns the farthest central node of `component` not close to a hub, or kMissing.
    [[nodiscard]] unsigned far_tip(const std::vector<unsigned>& component, float threshold) const {
        const auto& field = m_field;
        const auto& reach = m_reach;

        unsigned tip = kMissing;
        float best = -INFINITY;

        // Find the farthest central node.
        for (auto a : component) {
            const float w = width(field, a);

            // Nodes close to a hub, or not central, are skipped.
            if (reach[a] <= std::max(8.f, 2 * w + 2) || !central_candidate(a, threshold)) {
                continue;
            }

            const float score = reach[a] + 2 * w;

            // Keep the best.
            if (score > best) {
                best = score;
                tip = a;
            }
        }

        return tip;
    }

    // Add hubs at far tips until none are left.
    void add_tips(const std::vector<unsigned>& component, float threshold, Queue& pending) {
        // Until no tip is left.
        for (;;) {
            const unsigned tip = far_tip(component, threshold);

            // No tip, no more hubs.
            if (tip == kMissing) {
                break;
            }

            m_hubs.push_back(tip);
            m_reach[tip] = 0;
            pending.emplace(0, tip);
            expand_distance(m_field, m_graph, pending, m_reach);
        }
    }

    // Returns the central node of `component` farthest by `distances`, or the first hub.
    [[nodiscard]] unsigned furthest(
        const std::vector<unsigned>& component,
        const std::vector<float>& distances,
        float threshold,
        std::size_t first_hub
    ) const {
        const auto& field = m_field;

        unsigned tip = m_hubs[first_hub];
        float score = -INFINITY;

        // Find the tip farthest along the path.
        for (auto a : component) {
            // Only central nodes.
            if (central_candidate(a, threshold)) {
                const float value = distances[a] + 2 * width(field, a);

                // Keep the farthest.
                if (value > score) {
                    tip = a;
                    score = value;
                }
            }
        }

        return tip;
    }

    // Short tunnels can be narrower than an open area yet shorter than the normal destination
    // spacing. Preserve their centred geodesic diameter, not wall spokes.
    void add_span(
        const std::vector<unsigned>& component,
        float threshold,
        std::size_t first_hub,
        Queue& pending
    ) {
        const auto& field = m_field;
        const auto& graph = m_graph;
        auto& hubs = m_hubs;
        const auto n = m_graph.size();

        const unsigned from = furthest(component, m_reach, threshold, first_hub);
        std::vector<float> across(n, INFINITY);

        across[from] = 0;
        pending.emplace(0, from);
        expand_distance(field, graph, pending, across);
        const unsigned to = furthest(component, across, threshold, first_hub);

        // A long span adds both ends as hubs.
        if (across[to] > std::max(4.f, 2 * std::min(width(field, from), width(field, to)) + 1)) {
            // Each end.
            for (auto tip : {from, to}) {
                // The first hub is already there.
                if (tip != hubs[first_hub]) {
                    hubs.push_back(tip);
                }
            }
        }
    }

    const RoomDistanceField& m_field;  // The field.
    const Graph& m_graph;              // Its routing graph.
    std::vector<bool> m_completed;     // Nodes whose component is done.
    std::vector<bool> m_core_seen;     // Nodes in a core already.
    std::vector<float> m_reach;        // Distance to the nearest hub.
    std::vector<unsigned> m_hubs;      // The hubs so far.
};

std::vector<unsigned> area_centres(const RoomDistanceField& field, const Graph& graph) {
    HubFinder finder(field, graph);

    // Visit each component once.
    for (unsigned first = 0; first < graph.size(); ++first) {
        finder.add_component(first);
    }

    return finder.take();
}

// Grows an area from each centre and joins neighbouring areas at their portals.
class BackboneBuilder {
public:
    // Builds over `graph` of `field`, with the area centres of `result`.
    BackboneBuilder(const RoomDistanceField& field, const Graph& graph, RoomBackbone& result)
        : m_field(field),
          m_graph(graph),
          m_result(result),
          m_cost(graph.size(), INFINITY),
          m_owner(graph.size(), kMissing),
          m_parent(graph.size(), kMissing) {}

    // Grows the areas by cost from each area centre.
    void grow_areas() {
        const auto& field = m_field;
        const auto& graph = m_graph;
        auto& result = m_result;
        auto& cost = m_cost;
        auto& owner = m_owner;
        auto& parent = m_parent;

        Queue pending;

        // Start a search from each area centre.
        for (unsigned area = 0; area < result.centres.size(); ++area) {
            const auto a = result.centres[area];

            cost[a] = 0;
            owner[a] = area;
            pending.emplace(0, a);
        }

        // Grow the areas by cost.
        while (!pending.empty()) {
            const auto [value, a] = pending.top();
            pending.pop();

            // Stale entries are skipped.
            if (value != cost[a]) {
                continue;
            }

            // Each neighbour.
            for (auto b : graph[a]) {
                const float next = value + weight(field, a, b);

                // Keep a lower cost.
                if (next < cost[b]) {
                    cost[b] = next;
                    owner[b] = owner[a];
                    parent[b] = a;
                    pending.emplace(next, b);
                }
            }
        }
    }

    // Joins each pair of neighbouring areas at each of its boundary patches.
    void join_areas() {
        std::map<std::pair<unsigned, unsigned>, std::vector<Edge>> boundaries;

        // Find the edges between areas.
        for (unsigned a = 0; a < m_graph.size(); ++a) {
            // Each neighbour.
            for (auto b : m_graph[a]) {
                // Each edge once, between two owners.
                if (b > a && m_owner[a] != m_owner[b]) {
                    boundaries[{std::min(m_owner[a], m_owner[b]), std::max(m_owner[a], m_owner[b])}]
                        .push_back({a, b});
                }
            }
        }

        // Group each boundary into patches.
        for (const auto& [areas, edges] : boundaries) {
            (void)areas;
            auto patches = boundary_patches(edges);

            add_portals(edges, patches);
        }
    }

private:
    // Adds edge `a b` to the skeleton once.
    void add_edge(unsigned a, unsigned b) {
        const Edge edge{std::min(a, b), std::max(a, b)};

        // Add each new edge to the skeleton.
        if (m_selected.insert(edge).second) {
            m_result.skeleton[a].push_back(b);
            m_result.skeleton[b].push_back(a);
        }
    }

    // Walks back from `a` to its centre, adding the path to the skeleton.
    void attach(unsigned a) {
        auto& parent = m_parent;

        // Walk back to the centre.
        while (parent[a] != kMissing) {
            const auto b = parent[a];
            const Edge edge{std::min(a, b), std::max(a, b)};

            // Stop at an edge already in the skeleton.
            if (m_selected.contains(edge)) {
                break;
            }

            add_edge(a, b);
            a = b;
        }
    }

    // Joins boundary node `a`, of edge `i`, to the boundary nodes of the same owner next to `b`.
    void join_second(
        Components& patches,
        const std::map<unsigned, unsigned>& boundary_nodes,
        unsigned a,
        unsigned b,
        unsigned i
    ) const {
        const auto& graph = m_graph;
        const auto& owner = m_owner;

        // Each second neighbour.
        for (auto c : graph[b]) {
            const auto next = boundary_nodes.find(c);

            // Those on the boundary join.
            if (next != boundary_nodes.end() && owner[a] == owner[c]) {
                patches.join(i, next->second);
            }
        }
    }

    // Separate openings between the same areas are separate entrances. Keeping these connected
    // boundary patches preserves real loops around obstacles: groups `edges` into patches.
    [[nodiscard]] Components boundary_patches(const std::vector<Edge>& edges) const {
        const auto& graph = m_graph;
        const auto& owner = m_owner;

        Components patches(unsigned(edges.size()));
        std::map<unsigned, unsigned> boundary_nodes;

        // Each edge.
        for (unsigned i = 0; i < edges.size(); ++i) {
            // Each end node.
            for (auto a : edges[i]) {
                const auto [found, added] = boundary_nodes.emplace(a, i);

                // Edges that share a node join.
                if (!added) {
                    patches.join(i, found->second);
                }
            }
        }

        // Join edges with neighbouring nodes of the same owner.
        for (const auto& [a, i] : boundary_nodes) {
            // Each neighbour.
            for (auto b : graph[a]) {
                const auto found = boundary_nodes.find(b);

                // Neighbours on the boundary join.
                if (found != boundary_nodes.end() && owner[a] == owner[b]) {
                    patches.join(i, found->second);
                }

                // Also look one step further.
                if (owner[a] == owner[b]) {
                    join_second(patches, boundary_nodes, a, b, i);
                }
            }
        }

        return patches;
    }

    // Adds the best-scored edge of each patch of `edges` as a portal and its entrances.
    void add_portals(const std::vector<Edge>& edges, Components& patches) {
        const auto& field = m_field;
        const auto& cost = m_cost;
        auto& result = m_result;

        std::map<unsigned, unsigned> portals;

        const auto score = [&](unsigned i) {
            const auto [a, b] = edges[i];
            return cost[a] + weight(field, a, b) + cost[b];
        };

        // Keep the best edge of each patch.
        for (unsigned i = 0; i < edges.size(); ++i) {
            const auto key = patches.root(i);

            const auto [found, added] = portals.emplace(key, i);

            // A better score replaces it.
            if (!added && score(i) < score(found->second)) {
                found->second = i;
            }
        }

        // Add each patch's portal.
        for (const auto& [patch, index] : portals) {
            (void)patch;
            const auto [a, b] = edges[index];
            attach(a);
            attach(b);
            add_edge(a, b);
            result.entrances.push_back(a);
            result.entrances.push_back(b);
        }
    }

    const RoomDistanceField& m_field;  // The field.
    const Graph& m_graph;              // Its routing graph.
    RoomBackbone& m_result;            // The backbone being built.
    std::vector<float> m_cost;         // Cost from each node's centre.
    std::vector<unsigned> m_owner;     // Each node's area.
    std::vector<unsigned> m_parent;    // Each node's step towards its centre.
    std::set<Edge> m_selected;         // Skeleton edges.
};
}  // namespace

RoomBackbone room_backbone(
    RoomDistanceField& field, const Scene& scene, const BakeSettings& settings
) {
    RoomBackbone result;

    repair_backbone_floor_gaps(field, scene, settings);
    const auto graph = routing_graph(field, scene, settings);
    const unsigned n = unsigned(graph.size());

    result.skeleton.resize(n);
    result.centres = area_centres(field, graph);
    BackboneBuilder builder(field, graph, result);

    builder.grow_areas();
    builder.join_areas();

    return result;
}
}  // namespace openrac::lighting::bake_detail
