// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Consolidate small floor patches without joining rooms across lighting or enclosure boundaries.

#include <map>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_floor_map.h"
#include "enhanced/lighting/environment_probe_merge.h"

namespace openrac::lighting::bake_detail {
namespace {
constexpr unsigned kMissing = ~0u;
constexpr unsigned kTinyCells = 12;

// Both collision reachability and visible body/head clearance must agree on an open boundary.
bool open_boundary(
    const Scene& scene,
    const BakeSettings& settings,
    const EnvironmentFloor& a,
    const EnvironmentFloor& b,
    bool preserve_sky = true
) {
    // Different sky bands or heights do not merge.
    if ((preserve_sky && a.sky_band != b.sky_band) || std::abs(a.position[2] - b.position[2]) > 2) {
        return false;
    }

    // Check at two heights.
    for (const float height : {1.25f, 2.5f}) {
        auto p = a.position;
        auto q = b.position;

        p[2] = q[2] = std::max(a.position[2], b.position[2]) + height;
        const auto delta = add(q, mul(p, -1));
        const float distance = std::sqrt(dot(delta, delta));

        // A blocked line fails.
        if (distance > .01f
            && scene.occluded(
                p,
                mul(delta, 1 / distance),
                settings.ray_bias,
                std::max(settings.ray_bias, distance - .05f)
            )) {
            return false;
        }
    }

    return true;
}

// Report a stable representative colour without modifying any floor or GI sample.
Float3 median_light(std::span<const unsigned> cells, std::span<const EnvironmentFloor> floors) {
    Float3 result{};

    // The median per channel.
    for (unsigned axis = 0; axis < 3; ++axis) {
        std::vector<float> values;

        // Gather the channel.
        for (auto id : cells) {
            values.push_back(floors[id].light[axis]);
        }

        std::sort(values.begin(), values.end());
        const auto middle = values.size() / 2;

        result[axis] = (values[middle] + values[(values.size() - 1) / 2]) * .5f;
    }

    return result;
}

struct Boundary {
    bool direct = false;
};

// The inputs room merging reads.
struct SpaceInputs {
    const Scene& scene;                               // Visible geometry.
    const BakeSettings& settings;                     // Bake controls.
    std::span<const EnvironmentFloor> floors;         // Floors and their rooms.
    std::span<const EnvironmentFloorSample> samples;  // Source samples.
    std::span<const unsigned> index;                  // Each sample's floor, or kMissing.
};

// A rejected capture location must not sever a valid collision-floor connection. Bridge at most
// one missing sample, within three units, and recheck visible geometry and authored lighting.
class BoundaryScan {
public:
    // Scans with `in`; `small_patch` merges only across direct contacts by colour.
    BoundaryScan(const SpaceInputs& in, bool small_patch) : m_in(in), m_small_patch(small_patch) {}

    // Returns the rooms bordering `fragment`.
    std::map<unsigned, Boundary> scan(std::span<const unsigned> fragment) {
        const auto& floors = m_in.floors;
        const auto& samples = m_in.samples;
        const auto& index = m_in.index;

        // Check each floor's neighbours.
        for (auto a : fragment) {
            const auto authored = samples[floors[a].source].region;

            // Each neighbour of the floor's sample.
            for (auto source : samples[floors[a].source].neighbours) {
                // Direct neighbours.
                if (index[source] != kMissing) {
                    accept(a, source, false);
                    continue;
                }

                // Other regions are skipped.
                if (samples[source].region != authored) {
                    continue;
                }

                // And their neighbours.
                for (auto next : samples[source].neighbours) {
                    accept(a, next, true);
                }
            }
        }

        return std::move(m_result);
    }

private:
    // Small patches cannot establish a brightness/sky boundary by themselves. Keep hue and direct
    // visibility. Tight enclosed patches retain doorway protection; exposed slivers beside a wall
    // do not qualify as separate rooms. Returns false when floors `a` and `b` cannot merge,
    // otherwise turns their lights into colours.
    bool patch_colours(unsigned a, unsigned b, bool gap, Float3& light_a, Float3& light_b) const {
        const auto& floors = m_in.floors;

        // Gaps, and tight enclosed patches, keep their boundary.
        if (gap
            || (floors[a].sky_band == 0
                && std::min(floors[a].clearance, floors[b].clearance) < 1.25f)) {
            return false;
        }

        const float la = light_a[0] + light_a[1] + light_a[2];
        const float lb = light_b[0] + light_b[1] + light_b[2];

        // Compare colour, not brightness, when both are bright enough.
        if (std::min(la, lb) >= .03f) {
            light_a = mul(light_a, 1 / la);
            light_b = mul(light_b, 1 / lb);
        } else {
            light_a = light_b = {};
        }

        return true;
    }

    // Records the room of floor `source`'s floor as a boundary of floor `a` when they can merge;
    // `gap` bridges a missing sample.
    void accept(unsigned a, unsigned source, bool gap) {
        const auto& [scene, settings, floors, samples, index] = m_in;
        const auto small_patch = m_small_patch;
        auto& result = m_result;
        const auto authored = samples[floors[a].source].region;

        const auto b = index[source];

        // Skip missing floors, its own room, other media and other regions.
        if (b == kMissing || floors[b].room == floors[a].room
            || floors[b].underwater != floors[a].underwater || samples[source].region != authored) {
            return;
        }

        auto light_a = floors[a].light;
        auto light_b = floors[b].light;

        // Small patches only merge across direct contacts.
        if (small_patch) {
            // Patches merge by colour.
            if (!patch_colours(a, b, gap, light_a, light_b)) {
                return;
            }
        }

        // Different light does not merge.
        if (!similar_environment_light(light_a, light_b)) {
            return;
        }

        const auto d = add(floors[a].position, mul(floors[b].position, -1));

        const bool authored_mood = samples[floors[a].source].lighting_labels.has_value()
                                   && samples[source].lighting_labels.has_value();

        // Far gaps and blocked boundaries do not merge.
        if ((gap && dot(d, d) > 9)
            || !open_boundary(
                scene, settings, floors[a], floors[b], !small_patch && !authored_mood
            )) {
            return;
        }

        result[floors[b].room].direct |= !gap;
    }

    const SpaceInputs& m_in;                // What the scan reads.
    bool m_small_patch = false;             // Merge only across direct contacts by colour.
    std::map<unsigned, Boundary> m_result;  // Rooms found so far.
};

// Merges small or similar rooms into their neighbours.
struct SpaceMerge {
    const SpaceInputs& in;                      // What merging reads.
    std::vector<EnvironmentFloor>& floors;      // Floors, renumbered to their rooms.
    std::vector<std::vector<unsigned>>& rooms;  // Floors of each room.
    EnvironmentPlacementReport& report;         // Diagnostics.
    float minimum_space_area = 0;               // Smallest room kept on its own.
    const EnvironmentBakeSettings& options;     // Light similarity limits.

    // Returns the floor area of `room`.
    [[nodiscard]] float area(unsigned room) const {
        float result = 0;

        // Sum the room's area.
        for (auto id : rooms[room]) {
            result += floors[id].area;
        }

        return result;
    }

    // Small patches merge into much larger open neighbours: adds them to `boundaries`.
    void add_open_neighbours(
        unsigned room, float patch_area, std::map<unsigned, Boundary>& boundaries
    ) {
        const auto open = BoundaryScan(in, true).scan(rooms[room]);

        // Each open neighbour.
        for (const auto& [other, boundary] : open) {
            // Only much larger ones.
            if (area(other) >= std::max(minimum_space_area, 4 * patch_area)) {
                boundaries[other].direct |= boundary.direct;
            }
        }
    }

    // Picks the largest room of `boundaries`, of similar light when the room is `substantial`;
    // returns it, or kMissing, and whether it is joined across a gap.
    [[nodiscard]] std::pair<unsigned, bool> choose_target(
        unsigned room, const std::map<unsigned, Boundary>& boundaries, bool substantial
    ) const {
        unsigned target = kMissing;
        bool gap = false;

        // Pick a target among the boundaries.
        for (const auto& [other, boundary] : boundaries) {
            // Large rooms need similar light.
            if (substantial
                && !similar_environment_capture_light(
                    median_light(rooms[room], floors), median_light(rooms[other], floors), options
                )) {
                continue;
            }

            // Prefer the larger room.
            if (target == kMissing || rooms[other].size() > rooms[target].size()) {
                target = other;
                gap = !boundary.direct;
            }
        }

        return {target, gap};
    }

    // Merges `room` into a neighbour; returns true when it merged. Large rooms without known
    // moods stay.
    bool merge_room(unsigned room, bool known_moods) {
        const bool substantial =
            rooms[room].size() >= kTinyCells && area(room) >= minimum_space_area;

        // Large rooms without known moods stay.
        if (substantial && !known_moods) {
            return false;
        }

        const auto patch_area = area(room);
        auto boundaries = BoundaryScan(in, false).scan(rooms[room]);

        // Small patches merge into much larger open neighbours.
        if (patch_area < minimum_space_area) {
            add_open_neighbours(room, patch_area, boundaries);
        }

        const auto [target, gap] = choose_target(room, boundaries, substantial);

        // No target, no merge.
        if (target == kMissing) {
            return false;
        }

        // Move the room's floors.
        for (auto id : rooms[room]) {
            floors[id].room = target;
            rooms[target].push_back(id);
        }

        rooms[room].clear();
        ++report.merged_fragments;
        report.merged_graph_gaps += gap;

        return true;
    }

    // Describes `room` in the report.
    void describe(const std::vector<unsigned>& room) {
        const auto& samples = in.samples;
        const auto& index = in.index;

        EnvironmentSpaceDiagnostic diagnostic;

        diagnostic.cells = static_cast<unsigned>(room.size());

        // Empty rooms have an empty record.
        if (room.empty()) {
            report.spaces.push_back(diagnostic);
            return;
        }

        const auto& first = floors[room.front()];

        diagnostic.authored_region = samples[first.source].region;
        diagnostic.sky_band = first.sky_band;
        diagnostic.underwater = first.underwater;
        diagnostic.water_height = first.water_height;
        diagnostic.minimum = diagnostic.maximum = first.position;
        diagnostic.light = median_light(room, floors);

        // Grow the bounds over each floor.
        for (auto id : room) {
            // Per axis.
            for (unsigned axis = 0; axis < 3; ++axis) {
                diagnostic.minimum[axis] =
                    std::min(diagnostic.minimum[axis], floors[id].position[axis]);
                diagnostic.maximum[axis] =
                    std::max(diagnostic.maximum[axis], floors[id].position[axis]);
            }

            // Record neighbouring rooms.
            for (auto source : samples[floors[id].source].neighbours) {
                const auto other = index[source];

                // Only other rooms.
                if (other != kMissing && floors[other].room != first.room) {
                    diagnostic.neighbours.push_back(floors[other].room);
                }
            }
        }

        std::sort(diagnostic.neighbours.begin(), diagnostic.neighbours.end());
        diagnostic.neighbours.erase(
            std::unique(diagnostic.neighbours.begin(), diagnostic.neighbours.end()),
            diagnostic.neighbours.end()
        );
        report.spaces.push_back(std::move(diagnostic));
    }
};
}  // namespace

// NOLINTNEXTLINE(readability-function-size): nine inputs, an API the floor map and tests call
void merge_environment_spaces(
    const Scene& scene,
    const BakeSettings& settings,
    std::vector<EnvironmentFloor>& floors,
    std::span<const EnvironmentFloorSample> samples,
    std::vector<std::vector<unsigned>>& rooms,
    EnvironmentPlacementReport& report,
    float minimum_space_area,
    const EnvironmentBakeSettings& options,
    bool preserve_islands
) {
    report.spaces_before_merge = static_cast<unsigned>(rooms.size());
    report.merged_fragments = report.merged_graph_gaps = 0;
    report.spaces.clear();
    std::vector<unsigned> index(samples.size(), kMissing);

    // Map each sample to its floor.
    for (unsigned i = 0; i < floors.size(); ++i) {
        index[floors[i].source] = i;
    }

    const SpaceInputs in{scene, settings, floors, samples, index};
    SpaceMerge merge{in, floors, rooms, report, minimum_space_area, options};

    bool changed = !preserve_islands;

    const bool known_moods = std::all_of(samples.begin(), samples.end(), [](const auto& sample) {
        return sample.lighting_labels.has_value();
    });

    // Merge until nothing changes.
    while (changed) {
        changed = false;

        // Each room.
        for (unsigned room = 0; room < rooms.size(); ++room) {
            // Empty rooms are skipped.
            if (rooms[room].empty()) {
                continue;
            }

            changed |= merge.merge_room(room, known_moods);
        }
    }

    // Empty rooms are dropped unless islands are kept.
    if (!preserve_islands) {
        std::erase_if(rooms, [](const auto& room) { return room.empty(); });
    }

    // Number the rooms.
    for (unsigned room = 0; room < rooms.size(); ++room) {
        // Each floor.
        for (auto id : rooms[room]) {
            floors[id].room = room;
        }
    }

    // Describe each room.
    for (const auto& room : rooms) {
        merge.describe(room);
    }
}
}  // namespace openrac::lighting::bake_detail
