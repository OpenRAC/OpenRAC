// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Gameplay reachability and lighting-space segmentation for reflection captures.

#include "enhanced/lighting/environment_floor_map.h"

#include <map>
#include <queue>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_gi.h"
#include "enhanced/lighting/room_layout.h"

namespace openrac::lighting::bake_detail {
// Large brightness/hue changes are room boundaries even when floors connect through an opening.
bool similar_environment_light(Float3 a, Float3 b) {
    const float la = a[0] + a[1] + a[2];
    const float lb = b[0] + b[1] + b[2];

    // Brightness more than eight times apart differs.
    if (std::max(la, lb) > 8 * std::min(la, lb) + .5f) {
        return false;
    }

    // When one is dark, the colours are not compared.
    if (std::min(la, lb) < .03f) {
        return true;
    }

    float difference = 0;

    // Compare the normalised colours.
    for (unsigned axis = 0; axis < 3; ++axis) {
        difference += std::abs(a[axis] / la - b[axis] / lb);
    }

    return difference < 1.f;
}

namespace {
// Returns the sample halfway along edge `a b` of `input`, at `p`: a copy of `a` linked to both,
// with the mean water height and the shared height bounds when both ends have them.
EnvironmentFloorSample midpoint_sample(
    std::span<const EnvironmentFloorSample> input, unsigned a, unsigned b, Float3 p
) {
    auto sample = input[a];

    sample.position = p;
    sample.anchor = false;
    sample.neighbours = {a, b};

    const auto& water_a = input[a].water_height;
    const auto& water_b = input[b].water_height;

    // The midpoint's water height.
    if (water_a && water_b) {
        sample.water_height = (*water_a + *water_b) * .5f;
    }

    const auto& bounds_a = input[a].height_bounds;
    const auto& bounds_b = input[b].height_bounds;

    // And its height bounds.
    if (bounds_a && bounds_b) {
        sample.height_bounds = Float2{
            std::min((*bounds_a)[0], (*bounds_b)[0]), std::max((*bounds_a)[1], (*bounds_b)[1])
        };
    }

    return sample;
}

// Half-edge receivers exercise the blend boundaries between the original two-unit floor samples.
std::vector<EnvironmentFloorSample> refine_floor_map(
    std::span<const EnvironmentFloorSample> input
) {
    std::vector<EnvironmentFloorSample> result(input.begin(), input.end());
    std::map<Float2, std::vector<unsigned>> positions;

    // Index the floors by column.
    for (unsigned i = 0; i < result.size(); ++i) {
        positions[{result[i].position[0], result[i].position[1]}].push_back(i);
    }

    // Add a midpoint for each edge.
    for (unsigned a = 0; a < input.size(); ++a) {
        // Each neighbour.
        for (auto b : input[a].neighbours) {
            // A neighbour outside the list is an error.
            if (b >= input.size()) {
                throw std::runtime_error("invalid floor graph neighbour");
            }

            // Each edge once.
            if (b <= a) {
                continue;
            }

            // Both ends must share their medium.
            if (input[a].underwater != input[b].underwater
                || input[a].swimming_surface != input[b].swimming_surface) {
                continue;  // A midpoint cannot inherit one endpoint's medium across a waterline.
            }

            const auto p = mul(add(input[a].position, input[b].position), .5f);
            auto& at_position = positions[{p[0], p[1]}];

            // Midpoints near a floor are skipped.
            if (std::any_of(at_position.begin(), at_position.end(), [&](unsigned id) {
                    return std::abs(result[id].position[2] - p[2]) <= .75f;
                })) {
                // A real adaptive sample already owns this landing. An interpolated copy
                // must not inherit a second component or reflection medium at the same spot.
                continue;
            }

            const auto id = static_cast<unsigned>(result.size());

            at_position.push_back(id);
            result.push_back(midpoint_sample(input, a, b, p));
            result[a].neighbours.push_back(id);
            result[b].neighbours.push_back(id);
        }
    }

    return result;
}

// Floor support and capture clearance are independent: a low passage still needs influence coverage.
std::optional<Float3> supported(const Scene& scene, Float3& floor, const BakeSettings& settings) {
    floor[2] += .75f;
    const auto hit = scene.trace(floor, {0, 0, -1}, settings.ray_bias, 1.5f);

    // A miss or a steep surface is no floor.
    if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID
        || std::abs(unit({hit.hit.Ng_x, hit.hit.Ng_y, hit.hit.Ng_z})[2]) < .65f) {
        return {};
    }

    floor[2] -= hit.ray.tfar;
    auto start = floor;

    start[2] += .05f;
    const auto roof =
        scene.trace(start, {0, 0, 1}, settings.ray_bias, kEnvironmentCaptureHeight + .1f);

    // Match the walkability planner's 2.5-unit player clearance, rather than capture clearance.
    if (roof.ray.tfar + .05f < 2.5f) {
        return {};
    }

    const float height = std::min(kEnvironmentCaptureHeight, roof.ray.tfar - .05f);

    auto capture = floor;

    capture[2] += height;

    return capture;
}

// Returns which samples the floor graph reaches from an anchor.
std::vector<bool> reachable_floors(std::span<const EnvironmentFloorSample> samples) {
    std::vector<bool> reached(samples.size());
    std::queue<unsigned> pending;

    // Start from the anchors.
    for (unsigned i = 0; i < samples.size(); ++i) {
        // Only anchors.
        if (samples[i].anchor) {
            reached[i] = true;
            pending.push(i);
        }
    }

    // Flood through the graph.
    while (!pending.empty()) {
        const auto current = pending.front();

        pending.pop();

        // Each neighbour.
        for (auto next : samples[current].neighbours) {
            // A neighbour outside the list is an error.
            if (next >= samples.size()) {
                throw std::runtime_error("invalid floor graph neighbour");
            }

            // Visit each floor once.
            if (!reached[next]) {
                reached[next] = true;
                pending.push(next);
            }
        }
    }

    return reached;
}

// Turns floor samples into playable floors with their capture points, clearances and light.
struct FloorBuilder {
    const Scene& scene;                      // Visible geometry.
    const Scene& support_scene;              // Gameplay collision.
    const BakeSettings& settings;            // Bake controls.
    const EnvironmentBakeSettings& options;  // Capture limits.
    EnvironmentPlacementReport& report;      // Diagnostics.

    // Gameplay collision establishes the receiver floor. Lowers the capture of `floor` at
    // `ground` under any roof of the visible geometry, without requiring a render deck.
    void limit_by_roof(EnvironmentFloor& floor, Float3 ground) const {
        auto eye = ground;

        eye[2] += .05f;
        const float length = std::max(.01f, floor.capture[2] - eye[2] + .1f);
        const auto roof = scene.trace(eye, {0, 0, 1}, settings.ray_bias, length);

        // A roof lowers the capture.
        if (roof.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
            floor.capture[2] = std::min(floor.capture[2], eye[2] + roof.ray.tfar - .1f);
        }
    }

    // Keeps the capture of `floor`, at `ground`, below the water or the roof above it.
    void limit_by_water(EnvironmentFloor& floor, Float3 ground, bool swimming_surface) const {
        // Water limits the capture.
        if (floor.water_height) {
            // Underwater captures stay below the surface.
            if (floor.underwater) {
                floor.capture[2] = std::min(floor.capture[2], *floor.water_height - .3f);
                floor.receiver_height =
                    std::clamp(*floor.water_height - ground[2] - .5f, .1f, 2.5f);
            } else if (swimming_surface) {
                auto start = ground;

                start[2] += .05f;
                const auto roof = scene.trace(start, {0, 0, 1}, settings.ray_bias, 3.1f);

                floor.capture[2] = std::min(floor.capture[2], start[2] + roof.ray.tfar - .1f);
                floor.receiver_height = std::min(1.25f, std::max(.1f, roof.ray.tfar - .25f));
            }
        }
    }

    // Casts eight rays around `floor` for its clearance; returns how many hit a wall.
    unsigned measure_clearance(EnvironmentFloor& floor) const {
        floor.clearance = 8;
        unsigned walls = 0;

        // Cast eight rays around the floor.
        for (unsigned ray = 0; ray < 8; ++ray) {
            const float angle = float(ray) * kPi / 4;
            auto eye = floor.position;

            eye[2] += 1.25f;
            const auto hit =
                scene.trace(eye, {std::cos(angle), std::sin(angle), 0}, settings.ray_bias, 24);
            floor.clearance = std::min(floor.clearance, hit.ray.tfar);
            walls += hit.hit.geomID != RTC_INVALID_GEOMETRY_ID;
        }

        return walls;
    }

    // Widens the locality of open dry `floor` to its median open radius.
    void widen_locality(EnvironmentFloor& floor) const {
        std::array<float, 16> distances;
        auto eye = floor.position;

        eye[2] += 1.25f;

        // Cast sixteen rays around the floor.
        for (unsigned ray = 0; ray < 16; ++ray) {
            const float angle = float(ray) * kPi / 8;

            const auto hit = scene.trace(
                eye, {std::cos(angle), std::sin(angle), 0}, settings.ray_bias, options.box_distance
            );
            distances[ray] = hit.ray.tfar;
        }

        // A nearby bank in one direction must not force small captures across
        // an otherwise open view. Individual long links still require clear rays.
        std::sort(distances.begin(), distances.end());
        const float open_radius = distances[distances.size() / 2];

        // A wide opening widens the locality.
        if (open_radius > options.spacing) {
            floor.locality_radius = open_radius;
        }
    }

    // Returns the playable floor of sample `i`, or nothing when it has no support.
    // Returns the capture point over `sample`, moving `ground` onto its support; nothing, counted
    // as unsupported, when it has none.
    std::optional<Float3> capture_point(const EnvironmentFloorSample& sample, Float3& ground) {
        const auto position = sample.swimming_surface
                                  ? std::optional<Float3>{Float3{
                                        ground[0], ground[1], ground[2] + kEnvironmentCaptureHeight
                                    }}
                                  : supported(support_scene, ground, settings);

        // Unsupported floors are rejected.
        if (!position) {
            ++report.unsupported_floors;
            report.unsupported.push_back(sample.position);
        }

        return position;
    }

    // Says whether `floor`, at `ground`, has room for a capture, counting those that do not.
    void classify_candidate(EnvironmentFloor& floor, Float3 ground) {
        floor.capture_candidate = floor.capture[2] - ground[2] >= 2.55f;

        // Floors in water need room above the ground.
        if (floor.water_height) {
            floor.capture_candidate = floor.capture[2] - ground[2] >= .25f;
        }

        // Count receiver-only floors.
        if (!floor.capture_candidate) {
            ++report.receiver_only_floors;
        }
    }

    std::optional<EnvironmentFloor> floor_at(
        const EnvironmentFloorSample& sample, unsigned i, const CaptureGi& field
    ) {
        auto ground = sample.position;

        const auto position = capture_point(sample, ground);

        // Unsupported floors are rejected.
        if (!position) {
            return std::nullopt;
        }

        EnvironmentFloor floor;

        floor.capture = *position;

        // Gameplay collision establishes the receiver floor. Check the camera's
        // headroom in visible geometry independently, without requiring a render deck.
        if (&support_scene != &scene && !sample.swimming_surface) {
            limit_by_roof(floor, ground);
        }

        floor.position = ground;
        floor.water_height = sample.water_height;
        floor.underwater = sample.underwater;
        floor.swimming_surface = sample.swimming_surface;
        floor.island = sample.island;
        floor.component = sample.region;

        limit_by_water(floor, ground, sample.swimming_surface);

        classify_candidate(floor, ground);

        floor.source = i;
        floor.lighting_labels = sample.lighting_labels;
        const unsigned walls = measure_clearance(floor);

        const bool roof =
            scene.occluded(floor.capture, {0, 0, 1}, settings.ray_bias, options.box_distance);

        // Open dry floors may get a wider locality.
        if (!roof && !floor.underwater && options.box_distance > options.spacing) {
            widen_locality(floor);
        }

        report.floor_locality_radii.push_back(std::max(options.spacing, floor.locality_radius));
        report.floor_roofs.push_back(roof);
        floor.sky_band = sample.sky <= .1875f && roof && walls >= 5 ? 0 : 1;
        auto receiver = floor.position;

        receiver[2] += 1.25f;
        floor.light = field.sample(receiver, {0, 0, 1}, {0, 0, 1}, options);

        return floor;
    }
};

// Keeps each sample the floor graph reaches from an anchor that has support, as a playable floor.
std::vector<EnvironmentFloor> playable_floors(
    FloorBuilder& builder,
    std::span<const ProbeVolume> volumes,
    std::span<const EnvironmentFloorSample> samples
) {
    auto& report = builder.report;
    const auto reached = reachable_floors(samples);

    const CaptureGi field(volumes);
    std::vector<EnvironmentFloor> result;

    report.input_floors = static_cast<unsigned>(samples.size());
    report.floor_locality_radii.clear();
    report.floor_roofs.clear();

    // Keep each reached floor.
    for (unsigned i = 0; i < samples.size(); ++i) {
        // Unreached floors are rejected.
        if (!reached[i]) {
            ++report.rejected_floors;
            continue;
        }

        const auto floor = builder.floor_at(samples[i], i, field);

        // Supported floors are kept.
        if (floor) {
            result.push_back(*floor);
        }
    }

    report.playable_floors = static_cast<unsigned>(result.size());

    return result;
}

}  // namespace

namespace {
// Returns `input` with an island for each sample, from a room layout when any lacks one.
std::vector<EnvironmentFloorSample> islanded_samples(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> input,
    const BakeSettings& settings,
    EnvironmentPlacementReport& report
) {
    // Capture validation refines the floor graph, but orientation comes from the same
    // unrefined analysis as GI fitting and its debug view. Extra validation samples must
    // not change corridor axes.
    std::vector<EnvironmentFloorSample> samples(input.begin(), input.end());

    // Missing islands come from a layout.
    if (std::any_of(samples.begin(), samples.end(), [](const auto& floor) {
            return !floor.island;
        })) {
        samples = connected_room_floors(scene, input, settings, &report);
        const auto layout = room_layout(scene, samples, settings, false, true);

        // Copy each floor's island.
        for (unsigned a = 0; a < samples.size(); ++a) {
            samples[a].island = layout.owners[a];
            samples[a].island_clearance = layout.clearance[a];
        }
    }

    return samples;
}

// Original nodes and edge midpoints share the horizontal footprint of the source lattice: returns
// a quarter of the median squared edge length of `samples`, or 1 without edges.
float floor_footprint(const std::vector<EnvironmentFloorSample>& samples) {
    std::vector<float> edge_areas;

    // Gather the edge lengths.
    for (unsigned a = 0; a < samples.size(); ++a) {
        // Each neighbour.
        for (auto b : samples[a].neighbours) {
            // Each edge once.
            if (b <= a) {
                continue;
            }

            const auto d = add(samples[a].position, mul(samples[b].position, -1));
            const float squared = d[0] * d[0] + d[1] * d[1];

            // Skip coincident floors.
            if (squared > .01f) {
                edge_areas.push_back(squared);
            }
        }
    }

    float footprint = 1;

    // The footprint is the median.
    if (!edge_areas.empty()) {
        const auto middle = edge_areas.begin() + edge_areas.size() / 2;

        std::nth_element(edge_areas.begin(), middle, edge_areas.end());
        footprint = *middle * .25f;
    }

    return footprint;
}

// Returns the sample of each playable floor of `floors`, linked only to other playable floors.
std::vector<EnvironmentFloorSample> supported_samples(
    const std::vector<EnvironmentFloorSample>& refined, const std::vector<EnvironmentFloor>& floors
) {
    std::vector<EnvironmentFloorSample> supported;
    std::vector<unsigned> index(refined.size(), ~0u);

    // Copy each floor's sample.
    for (unsigned a = 0; a < floors.size(); ++a) {
        auto sample = refined[floors[a].source];

        sample.position = floors[a].position;
        sample.neighbours.clear();
        index[floors[a].source] = a;
        supported.push_back(std::move(sample));
    }

    // Map the neighbours to supported floors.
    for (unsigned a = 0; a < supported.size(); ++a) {
        // Each neighbour.
        for (auto b : refined[floors[a].source].neighbours) {
            // Only supported ones.
            if (index[b] != ~0u) {
                supported[a].neighbours.push_back(index[b]);
            }
        }
    }

    return supported;
}

// Gives each floor of `result` its island from `supported`, grouping them into rooms.
void assign_islands(
    EnvironmentFloorMap& result,
    const std::vector<EnvironmentFloorSample>& samples,
    const std::vector<EnvironmentFloorSample>& supported,
    EnvironmentPlacementReport& report
) {
    unsigned island_count = 0;

    // Count the islands.
    for (const auto& sample : samples) {
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the layout gave each its island
        island_count = std::max(island_count, *sample.island + 1);
    }

    result.rooms.resize(island_count);
    report.watershed.reserve(supported.size());

    // Record each floor's island.
    for (unsigned a = 0; a < result.floors.size(); ++a) {
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the layout gave each its island
        const auto island = *supported[a].island;

        result.floors[a].room = island;
        result.floors[a].clearance = supported[a].island_clearance;
        result.floors[a].neighbours = supported[a].neighbours;
        result.rooms[island].push_back(a);
        report.watershed.push_back(
            {supported[a].position,
             island,
             supported[a].island_clearance,
             supported[a].swimming_surface && !supported[a].underwater}
        );
    }
}

// A connected area of wide floors.
struct BroadArea {
    std::vector<unsigned> domain;  // Its floors.
    double area = 0;               // Their summed area.
};

// Floods the wide floors connected to `a` of the same component and medium, marking `visited`.
BroadArea broad_area_at(
    const std::vector<EnvironmentFloor>& floors,
    unsigned a,
    std::vector<bool>& visited,
    float spacing
) {
    BroadArea result{{a}, 0};
    auto& domain = result.domain;
    auto& area = result.area;

    visited[a] = true;

    // Flood the area.
    for (unsigned i = 0; i < domain.size(); ++i) {
        const auto& floor = floors[domain[i]];

        area += floor.area;

        // Each neighbour.
        for (auto next : floor.neighbours) {
            const auto& other = floors[next];

            // A wide floor of the same component and medium.
            if (!visited[next] && other.locality_radius > spacing
                && other.component == floor.component && other.underwater == floor.underwater
                && other.swimming_surface == floor.swimming_surface) {
                visited[next] = true;
                domain.push_back(next);
            }
        }
    }

    return result;
}

// Measure connected open space independently of watershed subdivisions. Small pockets retain
// nominal locality; broad seas/plains can share a view.
void limit_broad_localities(std::vector<EnvironmentFloor>& floors, float spacing) {
    const double broad_area = 4 * double(kPi) * spacing * spacing;
    std::vector<bool> visited(floors.size());

    // Find each broad area.
    for (unsigned a = 0; a < floors.size(); ++a) {
        // Visited and local floors are skipped.
        if (visited[a] || floors[a].locality_radius <= spacing) {
            continue;
        }

        const auto [domain, area] = broad_area_at(floors, a, visited, spacing);

        // Small areas lose their wide locality.
        if (area < broad_area) {
            // Each floor.
            for (auto i : domain) {
                floors[i].locality_radius = 0;
            }
        }
    }
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): seven inputs, an API placement and tests call
EnvironmentFloorMap environment_floor_map(
    const Scene& scene,
    std::span<const ProbeVolume> volumes,
    std::span<const EnvironmentFloorSample> input,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    EnvironmentPlacementReport& report,
    const Scene* gameplay_collision
) {
    const auto samples = islanded_samples(scene, input, settings, report);

    const auto refined = refine_floor_map(samples);
    EnvironmentFloorMap result;

    FloorBuilder builder{
        scene, gameplay_collision ? *gameplay_collision : scene, settings, options, report
    };

    result.floors = playable_floors(builder, volumes, refined);
    const float footprint = floor_footprint(samples);

    // Set each floor's area.
    for (auto& floor : result.floors) {
        floor.area = footprint * (floor.source < samples.size() ? 1.f : 1.5f);
    }

    const auto supported = supported_samples(refined, result.floors);

    assign_islands(result, samples, supported, report);
    limit_broad_localities(result.floors, options.spacing);

    // Record each floor's locality.
    for (unsigned i = 0; i < result.floors.size(); ++i) {
        report.floor_locality_radii[i] =
            std::max(options.spacing, result.floors[i].locality_radius);
    }

    merge_environment_spaces(
        scene,
        settings,
        result.floors,
        refined,
        result.rooms,
        report,
        options.minimum_space_area,
        options,
        true
    );
    report.lighting_spaces = static_cast<unsigned>(result.rooms.size());

    return result;
}
}  // namespace openrac::lighting::bake_detail
