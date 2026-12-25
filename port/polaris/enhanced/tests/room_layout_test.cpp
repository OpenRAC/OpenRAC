// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the room layout on small made-up scenes: its distance field, medial graph and rooms.

#include <cmath>
#include <functional>
#include <map>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/room_distance_field.h"
#include "polaris/enhanced/lighting/room_layout.h"
#include "polaris/enhanced/tests/room_fixtures.h"
#include "tests/check.h"

using namespace openrac::lighting;
using namespace openrac::lighting::bake_detail;
using openrac::lighting::bake_test::linked_rooms;

namespace {
// A connected corridor must remain one skeleton after ridge projection and smoothing.
void check_connected_skeleton(const RoomLayout& layout) {
    CHECK(!layout.medial_edges.empty());

    // An empty skeleton has nothing to check.
    if (layout.medial_edges.empty()) {
        return;
    }

    std::vector<std::vector<unsigned>> neighbours(layout.medial_points.size());

    // Build the adjacency.
    for (auto edge : layout.medial_edges) {
        neighbours[edge[0]].push_back(edge[1]);
        neighbours[edge[1]].push_back(edge[0]);
    }

    const auto root = layout.medial_edges.front()[0];
    std::vector<bool> seen(neighbours.size());
    std::vector<unsigned> pending{root};

    seen[root] = true;

    // Flood from the first node.
    for (unsigned i = 0; i < pending.size(); ++i) {
        // Each neighbour.
        for (auto b : neighbours[pending[i]]) {
            // Visit each node once.
            if (!seen[b]) {
                seen[b] = true;
                pending.push_back(b);
            }
        }
    }

    // Every node with edges is reached.
    for (unsigned i = 0; i < neighbours.size(); ++i) {
        CHECK(neighbours[i].empty() || seen[i]);
    }
}

void quad(BakeScene& scene, Float3 a, Float3 b, Float3 c, Float3 d) {
    BakeTriangle t;

    t.vertices = {a, b, c};
    scene.triangles.push_back(t);
    t.vertices = {a, c, d};
    scene.triangles.push_back(t);
}

std::vector<EnvironmentFloorSample> cardinal_floors(
    const std::function<bool(float, float)>& inside
) {
    std::vector<EnvironmentFloorSample> floors;
    std::map<std::pair<int, int>, unsigned> ids;

    // Lay out the floors inside the shape.
    for (int x = -26; x <= 26; ++x) {
        // Each Y.
        for (int y = -26; y <= 26; ++y) {
            // Only points inside.
            if (inside(float(x), float(y))) {
                ids[{x, y}] = static_cast<unsigned>(floors.size());
                floors.push_back({{float(x), float(y), 0}, 0, 0, false, {}});
            }
        }
    }

    // Link each floor to its right and upper neighbours.
    for (const auto& [p, a] : ids) {
        // Each direction.
        for (auto delta : {std::pair{1, 0}, std::pair{0, 1}}) {
            const auto next = ids.find({p.first + delta.first, p.second + delta.second});

            // Only existing neighbours.
            if (next != ids.end()) {
                floors[a].neighbours.push_back(next->second);
                floors[next->second].neighbours.push_back(a);
            }
        }
    }

    return floors;
}

void bent_medial_paths() {
    // Without and with a junction.
    for (bool junction : {false, true}) {
        BakeScene source;

        quad(source, {-30, -30, 0}, {30, -30, 0}, {30, 30, 0}, {-30, 30, 0});
        const std::vector<Float2> outline =
            junction
                ? std::vector<
                      Float2>{{-24, -3}, {24, -3}, {24, 3}, {3, 3}, {3, 24}, {-3, 24}, {-3, 3}, {-24, 3}}
                : std::vector<Float2>{{-24, -3}, {3, -3}, {3, 24}, {-3, 24}, {-3, 3}, {-24, 3}};

        // Add a wall for each outline edge.
        for (unsigned a = 0; a < outline.size(); ++a) {
            const auto p = outline[a], q = outline[(a + 1) % outline.size()];

            quad(source, {p[0], p[1], 0}, {q[0], q[1], 0}, {q[0], q[1], 8}, {p[0], p[1], 8});
        }

        const auto floors = cardinal_floors([&](float x, float y) {
            return (x > -24 && x < (junction ? 24 : 3) && std::abs(y) < 3)
                   || (std::abs(x) < 3 && y >= 3 && y < 24);
        });
        Scene scene(source);
        const auto layout = linked_rooms(scene, floors);

        CHECK(layout.rooms.size() == 1 && !layout.medial_edges.empty());
        check_connected_skeleton(layout);
        std::vector<unsigned> degree(layout.medial_points.size());

        // Every medial edge is clear.
        for (auto edge : layout.medial_edges) {
            CHECK(room_path_clear(
                scene, layout.medial_points[edge[0]], layout.medial_points[edge[1]], {}
            ));
            ++degree[edge[0]];
            ++degree[edge[1]];
        }

        // A junction has a node of degree three.
        if (junction) {
            CHECK(std::any_of(degree.begin(), degree.end(), [](auto d) { return d >= 3; }));
        } else {
            CHECK(!room_path_clear(scene, {-10, 0, 0}, {0, 10, 0}, {}));
        }
    }
}

void diagonal_distance_field() {
    BakeScene source;
    ProbeFrame orientation{{.6f, .8f}};

    auto p = [&](float x, float y, float z) {
        return orientation.to_world({x, y, z});
    };
    quad(source, p(-25, -3, 0), p(25, -3, 0), p(25, 3, 0), p(-25, 3, 0));
    quad(source, p(-25, -3, 0), p(25, -3, 0), p(25, -3, 8), p(-25, -3, 8));
    quad(source, p(-25, 3, 0), p(25, 3, 0), p(25, 3, 8), p(-25, 3, 8));
    Scene scene(source);
    const auto query = p(0, 1, 1.25f);
    const auto distance = room_wall_distance(scene, query);

    CHECK(distance.found && std::abs(distance.distance - 2) < .001f);
    const auto capped = room_wall_distance(scene, query, 1.f);

    CHECK(!capped.found && capped.distance == 1.f);
    const auto within_range = room_wall_distance(scene, query, 2.5f);

    CHECK(within_range.found && within_range.distance == distance.distance);
    // The input is deliberately world-axis cardinal. The previous implementation's diagonal
    // fixture supplied a diagonal graph and therefore never tested removal of the grid bias.
    auto floors = cardinal_floors([&](float x, float y) {
        const auto q = orientation.to_local({x, y, 0});
        return std::abs(q[0]) < 22 && std::abs(q[1]) < 2.5f;
    });

    // Set every floor's height bounds.
    for (auto& f : floors) {
        f.height_bounds = Float2{-1, 4};
    }

    const auto layout = linked_rooms(scene, floors);

    CHECK(layout.rooms.size() == 1 && !layout.medial_edges.empty());
    check_connected_skeleton(layout);
    double total = 0, following = 0;

    // Measure the edges along the diagonal.
    for (auto edge : layout.medial_edges) {
        const auto a = layout.medial_points[edge[0]], b = layout.medial_points[edge[1]];
        const auto d = add(b, mul(a, -1));
        const float length = std::hypot(d[0], d[1]);

        // Short edges are skipped.
        if (length < .01f) {
            continue;
        }

        total += length;

        // Count edges that follow the diagonal.
        if (std::abs((d[0] * .6f + d[1] * .8f) / length) > .95f) {
            following += length;
        }

        CHECK(room_path_clear(scene, a, b, {}));
    }

    CHECK(total > 20 && following / total > .8);

    // Raise every floor's height bounds.
    for (auto& f : floors) {
        f.height_bounds = Float2{-1, 16};
    }

    const auto higher = linked_rooms(scene, floors);

    CHECK(
        higher.medial_points == layout.medial_points && higher.medial_edges == layout.medial_edges
    );

    // Flip each triangle's winding.
    for (auto& triangle : source.triangles) {
        std::swap(triangle.vertices[0], triangle.vertices[2]);
    }

    Scene reversed(source);

    CHECK(std::abs(room_wall_distance(reversed, p(0, 1, 1.25f)).distance - 2) < .001f);
}

void curved_distance_field() {
    BakeScene source;

    quad(source, {-25, -25, 0}, {25, -25, 0}, {25, 25, 0}, {-25, 25, 0});
    constexpr unsigned segments = 32;

    // Two arcs.
    for (float radius : {12.f, 18.f}) {
        // Each segment.
        for (unsigned i = 0; i < segments; ++i) {
            const float a = float(i) * kPi / (2 * segments),
                        b = float(i + 1) * kPi / (2 * segments);
            quad(
                source,
                {radius * std::cos(a), radius * std::sin(a), 0},
                {radius * std::cos(b), radius * std::sin(b), 0},
                {radius * std::cos(b), radius * std::sin(b), 8},
                {radius * std::cos(a), radius * std::sin(a), 8}
            );
        }
    }

    const auto floors = cardinal_floors([](float x, float y) {
        return x > 0 && y > 0 && std::abs(std::hypot(x, y) - 15) < 2.2f;
    });
    Scene scene(source);
    const auto layout = linked_rooms(scene, floors);

    CHECK(layout.rooms.size() == 1 && layout.medial_ridge_samples > 0);
    check_connected_skeleton(layout);

    CHECK(!room_path_clear(scene, {15, 0, 0}, {0, 15, 0}, {}));

    // Every medial edge stays inside.
    for (auto edge : layout.medial_edges) {
        CHECK(
            room_path_clear(scene, layout.medial_points[edge[0]], layout.medial_points[edge[1]], {})
        );
    }
}

void field_domain() {
    RoomDistanceField field;

    field.domain[{0, 0, 0}] = {0};
    field.domain[{0, 2, 0}] = {0};
    CHECK(field.contains({0, 0, 0}, 0));
    CHECK(!field.contains({0, 0, 0}, 1));
    CHECK(!field.contains({0, 0, 4}, 0));
    CHECK(
        field.contains({.5f, .5f, 0}, 0)
    );  // Closed cell boundaries cannot depend on rounding direction.
    CHECK(!field.contains({.5002f, .5002f, 0}, 0));
    CHECK(!field.connects({0, 0, 0}, {2, 0, 0}, 0));
    field.domain[{0, 1, 0}] = {0};
    CHECK(field.connects({0, 0, 0}, {2, 0, 0}, 0));
}

// A wall within an endpoint margin must block both directions of a swimming connection.
void test_swimming_endpoint_clearance() {
    BakeScene source;
    constexpr float kWallX = -.049f;  // Between the overlap margin and the forward ray's near clip.

    quad(source, {kWallX, -1, 0}, {kWallX, 1, 0}, {kWallX, 1, 2}, {kWallX, -1, 2});
    Scene scene(source);
    const Float3 a{0, 0, 0}, b{1, 0, 0}, away{2, 0, 0};

    CHECK(!room_body_path_clear(scene, a, b, {}, true));
    CHECK(!room_body_path_clear(scene, b, a, {}, true));
    CHECK(room_body_path_clear(scene, b, away, {}, true));
    CHECK(room_body_path_clear(scene, away, b, {}, true));
}

}  // namespace

int main() {
    bent_medial_paths();
    diagonal_distance_field();
    curved_distance_field();
    field_domain();
    test_swimming_endpoint_clearance();

    return openrac::test::result();
}
