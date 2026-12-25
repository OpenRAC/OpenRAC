// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests interior inference on small made-up rooms and transitions.

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "polaris/enhanced/lighting/interiors.h"
#include "tests/check.h"
using namespace openrac::lighting::interiors;

namespace {
void quad(std::vector<Triangle>& t, Point a, Point b, Point c, Point d) {
    t.push_back({{a, b, c}});
    t.push_back({{a, c, d}});
}

std::vector<Triangle> room() {
    std::vector<Triangle> t;

    quad(t, {-12, -8, 0}, {12, -8, 0}, {12, 8, 0}, {-12, 8, 0});
    quad(t, {0, -8, 5}, {12, -8, 5}, {12, 8, 5}, {0, 8, 5});
    quad(t, {12, -8, 0}, {12, 8, 0}, {12, 8, 5}, {12, -8, 5});
    quad(t, {0, -8, 0}, {12, -8, 0}, {12, -8, 5}, {0, -8, 5});
    quad(t, {0, 8, 0}, {12, 8, 0}, {12, 8, 5}, {0, 8, 5});
    quad(t, {0, -8, 0}, {0, -2, 0}, {0, -2, 5}, {0, -8, 5});
    quad(t, {0, 2, 0}, {0, 8, 0}, {0, 8, 5}, {0, 2, 5});

    return t;
}

Transition portal() {
    Transition t{};

    t.inverse = {1, 0, 0, 0, 0, .5f, 0, 0, 0, 0, .4f, 0, 0, 0, -1, 1};
    t.light = {0, 1};
    t.ambient = {{{40, 40, 40}, {20, 20, 30}}};

    return t;
}

// Splits the indoor floor with an unsupported gap that does not obstruct endpoint visibility.
std::vector<Triangle> fragmented_room() {
    auto triangles = room();

    triangles.erase(triangles.begin(), triangles.begin() + 2);
    quad(triangles, {-12, -8, 0}, {6, -8, 0}, {6, 8, 0}, {-12, 8, 0});
    quad(triangles, {10, -8, 0}, {12, -8, 0}, {12, 8, 0}, {10, 8, 0});

    return triangles;
}

// Labels both disconnected floor patches when the same transition endpoint can see them.
void test_visible_floor_components_share_the_endpoint_label() {
    auto transition = portal();

    transition.inverse[0] = .25f;  // The endpoint search covers both sides of the floor gap.
    const auto result = infer(fragmented_room(), {transition});
    const auto label = result.seeds[1].label;
    unsigned patches = 0;
    bool all_labelled = true;

    // Check each region.
    for (const auto& region : result.regions) {
        const bool indoor_floor =
            std::any_of(region.cells.begin(), region.cells.end(), [&](unsigned cell) {
                const auto position = result.cells[cell].position;
                return position[0] > 2 && position[0] < 12 && std::abs(position[1]) < 8
                       && position[2] < 1;
            });

        // Roof and outdoor samples are outside the behaviour under test.
        if (indoor_floor) {
            ++patches;
            all_labelled = all_labelled && region.labels == std::vector<unsigned>{label};
        }
    }

    CHECK(patches == 2);
    CHECK(all_labelled);
}

// Leaves the distant component unlabelled when a real wall blocks the endpoint.
void test_endpoint_labels_do_not_cross_walls() {
    auto triangles = fragmented_room();

    quad(triangles, {7, -8, 0}, {7, 8, 0}, {7, 8, 5}, {7, -8, 5});
    auto transition = portal();

    transition.inverse[0] = .25f;
    const auto result = infer(triangles, {transition});
    unsigned checked = 0;
    bool labels_match = true;

    // Check each cell.
    for (const auto& cell : result.cells) {
        // Only the supported floor behind the wall must remain unresolved.
        if (cell.position[0] > 8 && cell.position[2] < 1) {
            labels_match = labels_match && result.regions[cell.component].labels.empty();
            ++checked;
        }
    }

    CHECK(checked > 0);
    CHECK(labels_match);
}

// Respects another authored transition even when the endpoint has an unobstructed view through it.
void test_endpoint_labels_stop_at_other_transitions() {
    auto entrance = portal();

    entrance.inverse[0] = .25f;
    auto boundary = entrance;

    boundary.id = 1;
    boundary.inverse[0] = 1;
    boundary.inverse[12] = -8;  // Boundary centred in the floor gap.
    boundary.light = {1, 2};
    const auto result = infer(fragmented_room(), {entrance, boundary});
    const auto expected = result.seeds[3].label;
    unsigned checked = 0;
    bool labels_match = true;

    // Check each cell.
    for (const auto& cell : result.cells) {
        // The distant floor belongs to the second transition's positive endpoint alone.
        if (cell.position[0] > 8 && cell.position[0] < 12 && std::abs(cell.position[1]) < 8
            && cell.position[2] < 1) {
            labels_match =
                labels_match
                && result.regions[cell.component].labels == std::vector<unsigned>{expected};
            ++checked;
        }
    }

    CHECK(checked > 0);
    CHECK(labels_match);
}

// Checks an open floor strip against one mood without relying on component numbering.
void check_floor_strip_label(
    const Result& result, unsigned expected, float minimum, float maximum
) {
    unsigned checked = 0;
    bool all_labelled = true;

    // Check each cell.
    for (const auto& cell : result.cells) {
        // Roof samples and other floor patches are outside this assertion.
        if (cell.position[0] > minimum && cell.position[0] < maximum && cell.position[2] < 1) {
            all_labelled =
                all_labelled
                && result.regions[cell.component].labels == std::vector<unsigned>{expected};
            ++checked;
        }
    }

    CHECK(checked > 0);
    CHECK(all_labelled);
}

// Carries an entrance label beyond its finite endpoint search into a visible disconnected patch.
void test_labels_propagate_between_floor_components() {
    const auto result = infer(fragmented_room(), {portal()});
    const unsigned expected = result.seeds[1].label;

    check_floor_strip_label(result, expected, 8, 12);
}

// Air routes can turn around a floor obstruction without inventing continuous walkable support.
void test_air_labels_route_around_floor_obstructions() {
    auto triangles = fragmented_room();

    quad(triangles, {7, -8, 0}, {7, 4, 0}, {7, 4, 5}, {7, -8, 5});
    const auto result = infer(triangles, {portal()});
    const unsigned expected = result.seeds[1].label;

    check_floor_strip_label(result, expected, 8, 12);
}

// A shorter enclosed-air route wins over a distant mood that can reach the same room indirectly.
void test_air_labels_prefer_the_shorter_route() {
    auto triangles = room();

    // Extend the enclosed room to 24 units, retaining the entrance at X=0.
    for (auto& triangle : triangles) {
        // Stretch the right side.
        for (auto& point : triangle.vertices) {
            // Only those corners.
            if (point[0] > 0) {
                point[0] *= 2;
            }
        }
    }

    triangles.erase(triangles.begin(), triangles.begin() + 2);
    quad(triangles, {-12, -8, 0}, {6, -8, 0}, {6, 8, 0}, {-12, 8, 0});
    quad(triangles, {10, -8, 0}, {12, -8, 0}, {12, 8, 0}, {10, 8, 0});
    quad(triangles, {18, -8, 0}, {24, -8, 0}, {24, 8, 0}, {18, 8, 0});
    auto entrance = portal();

    entrance.inverse[0] = .25f;
    auto boundary = portal();

    boundary.id = 1;
    boundary.inverse[12] = -8;
    boundary.light = {1, 2};
    const auto result = infer(triangles, {entrance, boundary});
    const unsigned expected = result.seeds[3].label;

    check_floor_strip_label(result, expected, 18, 24);
}

// NaNs and infinities must not bypass range checks and reach Embree's ray inputs.
void test_nonfinite_inference_settings() {
    const auto triangles = room();

    // Bad values.
    for (const float value :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        // Flat and sloped.
        for (const bool slope : {false, true}) {
            Settings settings;

            // Both the angular and the distance setting reject a value that is not finite.
            if (slope) {
                settings.slope_cosine = value;
            } else {
                settings.sky_distance = value;
            }

            bool rejected = false;

            // Bad settings must throw.
            try {
                (void)infer(triangles, {}, settings);
            } catch (const std::runtime_error&) {
                rejected = true;
            }

            CHECK(rejected);
        }
    }
}

// Authored barriers cut lighting routes without adding collision or enclosing outdoor seeds.
void test_authored_lighting_barriers_and_sources() {
    Settings settings;

    settings.lighting_sources = {{{4, 0, 2}, 1, {30, 40, 50}}, {{-6, 0, 2}, 2, {10, 10, 10}}};
    auto triangles = room();

    // A broad roof gives this open-sided exterior low sky exposure.
    quad(triangles, {-30, -30, 4}, {0, -30, 4}, {0, 30, 4}, {-30, 30, 4});
    const auto open = infer(triangles, {}, settings);

    quad(settings.lighting_barriers, {7, -8, 0}, {7, 8, 0}, {7, 8, 5}, {7, -8, 5});
    const auto divided = infer(triangles, {}, settings);

    CHECK(divided.walkable_edges == open.walkable_edges);
    CHECK(divided.source_labels == std::vector<unsigned>({0, ~0u}));
    CHECK(divided.blocked_portal_edges > 0);
    bool reached_near = false;
    bool checked_far = false;
    bool checked_exterior = false;

    // Check each cell.
    for (std::size_t i = 0; i < divided.cells.size(); ++i) {
        const auto& cell = divided.cells[i];

        // The divided source floor.
        if (cell.position[2] < 1 && cell.position[0] == 4 && cell.position[1] == 0) {
            CHECK(divided.source_cell_labels[i] == 0);
            reached_near = true;
        }

        // The open floor.
        if (cell.position[2] < 1 && cell.position[0] == 10 && cell.position[1] == 0) {
            CHECK(open.source_cell_labels[i] == 0);
            CHECK(divided.source_cell_labels[i] == kUnreachedSourceCell);
            checked_far = true;
        }

        // The far floor is dark.
        if (cell.position[2] < 1 && cell.position[0] == -6 && cell.position[1] == 0) {
            CHECK(cell.sky <= .2f);
            CHECK(divided.source_cell_labels[i] == kUnreachedSourceCell);
            // Floor heights come from ray hits, so they are only near 0 (Embree 4.4: 5e-7).
            CHECK(std::any_of(divided.cells.begin(), divided.cells.end(), [&](const Cell& indoor) {
                return indoor.position[0] == 4 && indoor.position[1] == 0 && indoor.position[2] < 1
                       && indoor.component == cell.component;
            }));
            checked_exterior = true;
        }
    }

    CHECK(reached_near);
    CHECK(checked_far);
    CHECK(checked_exterior);
}

// A placed object lights its own room, apart from what is authored, and never the open.
void test_placed_sources_label_enclosed_floors() {
    Settings settings;

    settings.placed_sources = {{{4, 0, 1.25f}, 2, {74, 76, 81}}, {{-6, 0, 1.25f}, 0, {63, 63, 63}}};
    const auto placed = infer(room(), {}, settings);

    CHECK(placed.placed_labels == std::vector<unsigned>({0, ~0u}));
    CHECK(placed.source_cell_labels.empty());
    CHECK(placed.placed_cell_labels.size() == placed.cells.size());
    unsigned indoors = 0;

    for (std::size_t i = 0; i < placed.cells.size(); ++i) {
        const auto& position = placed.cells[i].position;

        if (position[2] > 1) {
            continue;
        }

        if (position[0] > 2 && position[0] < 11 && std::abs(position[1]) < 7) {
            CHECK(placed.placed_cell_labels[i] == 0);
            ++indoors;
        } else if (position[0] < -2) {
            CHECK(placed.placed_cell_labels[i] == kUnreachedSourceCell);
        }
    }

    CHECK(indoors > 0);

    // Authored evidence keeps its labels and its own cells beside a placed source.
    settings.lighting_sources = {{{4, 0, 2}, 1, {30, 40, 50}}};
    const auto both = infer(room(), {}, settings);

    CHECK(both.source_labels == std::vector<unsigned>({0}));
    CHECK(both.placed_labels == std::vector<unsigned>({1, ~0u}));
    CHECK(infer(room(), {}).placed_cell_labels.empty());
}

}  // namespace

void sloping_tunnel_floor() {
    std::vector<Triangle> triangles;

    quad(triangles, {-8, -2, -2}, {8, -2, 2}, {8, 2, 2}, {-8, 2, -2});
    quad(triangles, {-8, -2, 2}, {8, -2, 6}, {8, 2, 6}, {-8, 2, 2});
    Settings settings;

    settings.spacing = 1;
    const auto result = infer(triangles, {}, settings);
    unsigned floor_cells = 0;

    // Count the sloped floor cells.
    for (const auto& cell : result.cells) {
        // Only those in the tunnel.
        if (std::abs(cell.position[1]) < 1.5f && std::abs(cell.position[0]) < 7
            && std::abs(cell.position[2] - .25f * cell.position[0]) < .01f) {
            ++floor_cells;
        }
    }

    CHECK(floor_cells >= 39);
    CHECK(!result.walkable_edges.empty());
}

// A doorway offset between coarse rows needs fine samples only around the failed links.
// Solid walls, low headroom and authored lighting cuts must retain their boundaries.
void adaptive_floor_boundaries() {
    const auto connected = [](const Result& result) {
        const auto nearest = [&](Point p) {
            return std::min_element(
                       result.cells.begin(), result.cells.end(), [&](auto a, auto b) {
                           const auto distance = [&](const auto& c) {
                               float sum = 0;

                               // Squared distance.
                               for (unsigned k = 0; k < 3; ++k) {
                                   const float d = c.position[k] - p[k];
                                   sum += d * d;
                               }
                               return sum;
                           };
                           return distance(a) < distance(b);
                       }
            )->component;
        };
        return nearest({-2, 0, 0}) == nearest({4, 0, 0});
    };
    std::vector<Triangle> floor;

    quad(floor, {-6, -4, 0}, {6, -4, 0}, {6, 4, 0}, {-6, 4, 0});
    CHECK(infer(floor, {}).refined_cells == 0);

    // Run three variants.
    for (unsigned variant = 0; variant < 3; ++variant) {
        auto triangles = floor;

        // Variant 1 adds a wall.
        if (variant == 1) {
            quad(triangles, {1, -4, 0}, {1, 4, 0}, {1, 4, 4}, {1, -4, 4});
        } else {
            quad(triangles, {1, -4, 0}, {1, .3f, 0}, {1, .3f, 4}, {1, -4, 4});
            quad(triangles, {1, 1.7f, 0}, {1, 4, 0}, {1, 4, 4}, {1, 1.7f, 4});

            // Variant 2 adds a ledge.
            if (variant == 2) {
                quad(triangles, {0, .3f, 2}, {2, .3f, 2}, {2, 1.7f, 2}, {0, 1.7f, 2});
                quad(triangles, {-1, -2, 3.25f}, {3, -2, 3.25f}, {3, 3, 3.25f}, {-1, 3, 3.25f});
            }
        }

        const auto adaptive = infer(triangles, {});

        CHECK(adaptive.refined_cells > 0);
        CHECK(connected(adaptive) == (variant == 0));
        Settings dense;

        dense.spacing = 1;
        const auto uniform = infer(triangles, {}, dense);

        CHECK(uniform.refined_cells == 0);
        CHECK(adaptive.cells.size() < uniform.cells.size());
        CHECK(connected(uniform) == connected(adaptive));
        Settings limited;

        limited.max_cells = 35;
        bool rejected = false;

        // Too many cells must throw.
        try {
            (void)infer(triangles, {}, limited);
        } catch (const std::runtime_error&) {
            rejected = true;
        }

        CHECK(rejected);
    }

    Settings authored;

    quad(authored.lighting_barriers, {1, -4, 0}, {1, 4, 0}, {1, 4, 4}, {1, -4, 4});
    CHECK(infer(floor, {}, authored).refined_cells == 0);
}

int main() {
    adaptive_floor_boundaries();
    sloping_tunnel_floor();
    test_authored_lighting_barriers_and_sources();
    test_placed_sources_label_enclosed_floors();
    test_nonfinite_inference_settings();
    test_labels_propagate_between_floor_components();
    test_air_labels_route_around_floor_obstructions();
    test_air_labels_prefer_the_shorter_route();
    test_visible_floor_components_share_the_endpoint_label();
    test_endpoint_labels_do_not_cross_walls();
    test_endpoint_labels_stop_at_other_transitions();
    const auto t = portal();

    // Check two points.
    for (Point p : {Point{1, 2, 3}, Point{-5, 4, -2}}) {
        const auto q = world(t, local(t, p));

        // Each axis survives the round trip.
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(std::abs(q[i] - p[i]) < .001f);
        }
    }

    CHECK(crosses_transition(t, {-2, 0, 2}, {2, 0, 2}));
    CHECK(!crosses_transition(t, {-2, 4, 2}, {2, 4, 2}));
    auto rotated = t;

    rotated.inverse = {0, .5f, 0, 0, -1, 0, 0, 0, 0, 0, .4f, 0, 0, 0, -1, 1};
    const auto sample = world(rotated, {.5f, -.7f, .3f});
    const auto roundtrip = local(rotated, sample);

    CHECK(std::abs(roundtrip[0] - .5f) < .001f && std::abs(roundtrip[1] + .7f) < .001f);
    CHECK(crosses_transition(rotated, world(rotated, {-2, 0, 0}), world(rotated, {2, 0, 0})));
    auto triangles = room();
    auto result = infer(triangles, {t});

    CHECK(result.seeds.size() == 2);
    CHECK(result.blocked_portal_edges > 0);
    CHECK(
        std::any_of(
            result.walkable_edges.begin(), result.walkable_edges.end(), [&](const auto& edge) {
                return result.cells[edge[0]].component != result.cells[edge[1]].component;
            }
        )
    );  // Lighting transitions cut labels, not physical reachability.

    CHECK(result.seeds[0].cell >= 0 && result.seeds[1].cell >= 0);

    // Both seeds found.
    if (result.seeds[0].cell >= 0 && result.seeds[1].cell >= 0) {
        const auto a = result.cells[result.seeds[0].cell].component,
                   b = result.cells[result.seeds[1].cell].component;
        CHECK(a != b);
        CHECK(result.regions[a].labels.size() == 1 && result.regions[b].labels.size() == 1);
        CHECK(result.regions[a].sky > result.regions[b].sky);
        CHECK(result.regions[b].sky < .35f);
    }

    // Flip each triangle.
    for (auto& tri : triangles) {
        std::swap(tri.vertices[0], tri.vertices[2]);
    }

    const auto reversed = infer(triangles, {t});

    CHECK(reversed.cells.size() == result.cells.size());
    CHECK(reversed.regions.size() == result.regions.size());
    // A second entrance without an authored boundary must expose conflicting
    // labels, not silently choose the nearer light set.
    auto open = room();

    open.resize(8);
    const auto ambiguous = infer(open, {t});

    CHECK(std::any_of(ambiguous.regions.begin(), ambiguous.regions.end(), [](const Region& r) {
        return r.labels.size() > 1;
    }));
    // Stacked roof/floor samples survive rather than being flattened to XY.
    CHECK(std::any_of(result.cells.begin(), result.cells.end(), [](const Cell& c) {
        return c.position[2] > 4;
    }));
    auto water = room();

    water[0].support = false;
    water[1].support = false;
    const auto no_ground = infer(water, {t});

    CHECK(std::none_of(no_ground.cells.begin(), no_ground.cells.end(), [](const Cell& c) {
        return c.position[2] < 1;
    }));
    auto singular = t;

    singular.inverse.fill(0);
    bool rejected = false;

    // A singular transform must throw.
    try {
        (void)infer(triangles, {singular});
    } catch (...) {
        rejected = true;
    }

    CHECK(rejected);

    return openrac::test::result();
}
