// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Ridge-biased connections and collision-checked smoothing of a sparse distance field.

#include <algorithm>
#include <format>
#include <set>
#include <stdexcept>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/room_backbone.h"
#include "polaris/enhanced/lighting/room_distance_field.h"
#include "polaris/enhanced/lighting/room_layout.h"

namespace openrac::lighting::bake_detail {
namespace {
using Edge = std::array<unsigned, 2>;

Edge edge(unsigned a, unsigned b) {
    return {std::min(a, b), std::max(a, b)};
}

float distance(Float3 a, Float3 b) {
    const auto d = add(a, mul(b, -1));

    return std::sqrt(dot(d, d));
}

// Checks and simplifies medial paths over one distance field.
class MedialPaths {
public:
    // Checks against `scene` and `field`.
    MedialPaths(const Scene& scene, const RoomDistanceField& field, const BakeSettings& settings)
        : m_scene(scene),
          m_field(field),
          m_settings(settings) {}

    // True when the segment from `a` to `b` in `room` is clear.
    [[nodiscard]] bool clear_segment(Float3 a, Float3 b, unsigned room) const {
        const auto& scene = m_scene;
        const auto& field = m_field;
        const auto& settings = m_settings;

        // The ray checks differ by direction, and a path may walk a segment either way: both must pass.
        auto clear = [&](Float3 from, Float3 to) {
            return field.path_clear(scene, from, to, room, settings);
        };

        // The field must connect the points.
        if (!field.connects(a, b, room)) {
            return false;
        }

        // Clear both ways is enough.
        if (clear(a, b) && clear(b, a)) {
            return true;
        }

        return field.water_footprint
               && !(field.swimming_rooms[room] && !field.submerged_rooms[room])
               && room_supported_path_clear(scene, a, b, settings)
               && room_supported_path_clear(scene, b, a, settings);
    }

    // Split a chain where a straight segment no longer follows it, and at a bounded length.
    void simplify(
        std::span<const unsigned> path,
        std::span<const Float3> points,
        unsigned room,
        std::vector<Edge>& output
    ) const {
        // A path needs two points.
        if (path.size() < 2) {
            return;
        }

        std::vector<Edge> pending{{0, static_cast<unsigned>(path.size() - 1)}};

        // Split intervals until each is straight enough.
        while (!pending.empty()) {
            const auto interval = pending.back();

            pending.pop_back();
            const auto a = points[path[interval[0]]];
            const auto b = points[path[interval[1]]];
            unsigned split = farthest_point(path, points, interval);

            // Long chords split in the middle.
            if (split == interval[0] && distance(a, b) > 12 && interval[1] > interval[0] + 1) {
                split = (interval[0] + interval[1]) / 2;
            }

            // A blocked chord must split.
            if (split == interval[0] && !clear_segment(a, b, room)) {
                // A blocked single step is an error.
                if (interval[1] == interval[0] + 1) {
                    blocked_step(a, b, room);
                }

                split = (interval[0] + interval[1]) / 2;
            }

            // A straight interval is one edge.
            if (split == interval[0]) {
                output.push_back({path[interval[0]], path[interval[1]]});
            } else {
                pending.push_back({split, interval[1]});
                pending.push_back({interval[0], split});
            }
        }
    }

    // The collision scene.
    [[nodiscard]] const Scene& scene() const { return m_scene; }

    // The traversal settings.
    [[nodiscard]] const BakeSettings& settings() const { return m_settings; }

private:
    // Returns the point of `interval` farthest from its chord, past the error limit, or its start.
    [[nodiscard]] unsigned farthest_point(
        std::span<const unsigned> path, std::span<const Float3> points, Edge interval
    ) const {
        const auto& field = m_field;
        const auto a = points[path[interval[0]]];
        const auto b = points[path[interval[1]]];
        const auto d = add(b, mul(a, -1));
        unsigned split = interval[0];
        float error = .5625f * field.step * field.step;

        // Find the point farthest from the chord.
        for (unsigned i = interval[0] + 1; i < interval[1]; ++i) {
            const auto q = add(points[path[i]], mul(a, -1));
            const float t = std::clamp(dot(q, d) / std::max(.0001f, dot(d, d)), 0.f, 1.f);
            const auto offset = add(q, mul(d, -t));

            // Keep the farthest.
            if (dot(offset, offset) > error) {
                error = dot(offset, offset);
                split = i;
            }
        }

        return split;
    }

    // Throws for the blocked single step from `a` to `b` in `room`.
    [[noreturn]] void blocked_step(Float3 a, Float3 b, unsigned room) const {
        throw std::runtime_error(
            std::format(
                "invalid medial field connection in room {} (swimming {}): {} {} {} to {} {} {}",
                room,
                bool(m_field.swimming_rooms[room]),
                a[0],
                a[1],
                a[2],
                b[0],
                b[1],
                b[2]
            )
        );
    }

    const Scene& m_scene;              // Collision.
    const RoomDistanceField& m_field;  // Connectivity.
    const BakeSettings& m_settings;    // Traversal limits.
};

// Smooth only degree-two points. Junctions/endpoints retain topology, and each candidate must
// keep its clearance and remain connected over real floor geometry. Moves the free points of
// `layout`.
void smooth_medial(
    RoomLayout& layout,
    const MedialPaths& paths,
    const std::vector<std::vector<unsigned>>& skeleton,
    const std::vector<bool>& fixed,
    const RoomDistanceField& field
) {
    const auto& scene = paths.scene();
    const auto& settings = paths.settings();
    auto& medial_points = layout.medial_points;
    const auto& medial_owners = layout.medial_owners;
    const auto n = medial_points.size();

    const auto original = medial_points;

    // Move each free path point.
    for (unsigned a = 0; a < n; ++a) {
        // Only free points with two edges.
        if (skeleton[a].size() == 2 && !fixed[a]) {
            const auto left = skeleton[a][0];
            const auto right = skeleton[a][1];

            // Neighbours in other rooms are skipped.
            if (medial_owners[left] != medial_owners[a]
                || medial_owners[right] != medial_owners[a]) {
                continue;
            }

            const auto proposed =
                add(mul(original[a], .5f), mul(add(original[left], original[right]), .25f));
            const auto floor = field.swimming_rooms[medial_owners[a]]
                                   ? std::optional<Float3>{proposed}
                                   : room_floor_position(scene, proposed, settings);

            // The new point must keep clear segments.
            if (!floor || !paths.clear_segment(original[a], *floor, medial_owners[a])
                || !paths.clear_segment(medial_points[left], *floor, medial_owners[a])
                || !paths.clear_segment(*floor, medial_points[right], medial_owners[a])) {
                continue;
            }

            auto eye = *floor;

            eye[2] += 1.25f;

            const auto room = medial_owners[a];

            // Except on surface water, the point must not move closer to a wall.
            if (!(field.water_footprint && field.swimming_rooms[room]
                  && !field.submerged_rooms[room])
                && room_wall_distance(scene, eye).distance + .2f * field.step
                       < field.nodes[a].wall.distance) {
                continue;
            }

            medial_points[a] = *floor;
        }
    }
}

// Returns the path from junction `a` through `b`, up to the next junction or fixed point.
std::vector<unsigned> walk_path(
    const std::vector<std::vector<unsigned>>& skeleton,
    const std::vector<bool>& fixed,
    std::set<Edge>& visited,
    unsigned a,
    unsigned b
) {
    std::vector<unsigned> path{a};
    unsigned previous = a;
    unsigned current = b;

    // Walk along the path.
    for (;;) {
        visited.insert(edge(previous, current));
        path.push_back(current);

        // Stop at a junction or a fixed point.
        if (skeleton[current].size() != 2 || fixed[current]) {
            break;
        }

        const auto next =
            skeleton[current][0] == previous ? skeleton[current][1] : skeleton[current][0];
        previous = current;
        current = next;
    }

    return path;
}

// Preserve medium transitions as checked field edges; simplify each side inside its own known
// domain rather than treating a lighting tag as a wall. Adds the edges of `path` to `layout`.
void add_path_edges(
    RoomLayout& layout, const MedialPaths& paths, const std::vector<unsigned>& path
) {
    const auto& medial_owners = layout.medial_owners;
    auto& medial_edges = layout.medial_edges;

    unsigned start = 0;

    // Split the path where the room changes.
    for (unsigned i = 1; i < path.size(); ++i) {
        // Same room continues.
        if (medial_owners[path[i]] == medial_owners[path[i - 1]]) {
            continue;
        }

        paths.simplify(
            std::span(path).subspan(start, i - start),
            layout.medial_points,
            medial_owners[path[start]],
            medial_edges
        );
        medial_edges.push_back({path[i - 1], path[i]});
        start = i;
    }

    paths.simplify(
        std::span(path).subspan(start),
        layout.medial_points,
        medial_owners[path[start]],
        medial_edges
    );
}

// Trace each path from a junction or fixed point of `skeleton` into `layout`'s edges.
void trace_medial(
    RoomLayout& layout,
    const MedialPaths& paths,
    const std::vector<std::vector<unsigned>>& skeleton,
    const std::vector<bool>& fixed
) {
    const auto n = skeleton.size();

    std::set<Edge> visited;

    // Trace each path from a junction.
    for (unsigned a = 0; a < n; ++a) {
        // Free path points are skipped.
        if (skeleton[a].size() == 2 && !fixed[a]) {
            continue;
        }

        // Each edge.
        for (auto b : skeleton[a]) {
            // Visited edges are skipped.
            if (visited.contains(edge(a, b))) {
                continue;
            }

            add_path_edges(layout, paths, walk_path(skeleton, fixed, visited, a, b));
        }
    }
}
}  // namespace

void RoomLayout::rebuild_medial(
    const Scene& scene, std::span<const EnvironmentFloorSample> floors, const BakeSettings& settings
) {
    medial_edges.clear();
    medial_centres.clear();
    medial_entrances.clear();
    medial_points.clear();
    medial_owners.clear();
    medial_display_offsets.clear();
    auto field = room_distance_field(scene, floors, *this, settings);

    medial_cell_size = field.step;
    medial_ridge_samples = static_cast<unsigned>(
        std::count_if(field.nodes.begin(), field.nodes.end(), [](const auto& n) { return n.ridge; })
    );
    auto backbone = room_backbone(field, scene, settings);
    const auto n = field.nodes.size();

    // Copy the node positions.
    for (const auto& node : field.nodes) {
        medial_points.push_back(node.position);
        medial_owners.push_back(node.room);
    }

    auto& skeleton = backbone.skeleton;

    medial_centres = std::move(backbone.centres);
    medial_entrances = std::move(backbone.entrances);
    std::vector<bool> fixed(n);

    // Fix the centres.
    for (auto a : medial_centres) {
        fixed[a] = true;
    }

    // And the entrances.
    for (auto a : medial_entrances) {
        fixed[a] = true;
    }

    const MedialPaths paths(scene, field, settings);

    smooth_medial(*this, paths, skeleton, fixed, field);
    trace_medial(*this, paths, skeleton, fixed);

    connect_room_links(*this, field, scene, settings);
}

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
}  // namespace openrac::lighting::bake_detail
