// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Builds the spatial placement (spatial_placement.h): the watershed of the level's open space and
// the GI and reflection volumes fitted to it.

#include "enhanced/lighting/spatial_placement.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <stdexcept>

#include "common/log.h"
#include "common/profiler.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/environment_gi.h"

namespace openrac::lighting::bake_detail {
namespace {
// Throws when the reflection fit of `result` is uncovered or over its limits.
void check_reflection_fit(const SpatialPlacement& result) {
    // Reflections must be covered and within budget.
    if (result.reflection.uncovered || result.reflection.over_budget
        || result.reflection.volume_limit_exceeded) {
        throw std::runtime_error(
            std::format(
                "layered reflection fit: {} basins, {} volumes, {} uncovered, {} infeasible boxes, "
                "count limit {}",
                result.field.basins.size(),
                result.reflection.volumes.size(),
                result.reflection.uncovered,
                result.reflection.over_budget,
                result.reflection.volume_limit_exceeded
            )
        );
    }
}

// The cell of `span` nearest height `target`, or ~0u without cells.
unsigned nearest_span_cell(const SpatialWatershed& field, const SpatialSpan& span, float target) {
    unsigned cell = ~0u;
    float closest = INFINITY;

    // Each cell of the span.
    for (auto i : span.cells) {
        const float d = std::abs(span.height(field.cells[i].position) - target);

        // Keep the nearest.
        if (d < closest) {
            closest = d;
            cell = i;
        }
    }

    return cell;
}

// Gives each floor of `field`'s spans its nearest cell's basin in `layout`.
void assign_floor_cells(
    const SpatialWatershed& field, std::vector<EnvironmentFloorSample>& floors, RoomLayout& layout
) {
    // Map each floor to its nearest cell.
    for (const auto& span : field.spans) {
        // Each floor of the span.
        for (auto source : span.sources) {
            const float target = std::min(span.top, span.height(floors[source].position) + 1.25f);
            const unsigned cell = nearest_span_cell(field, span, target);

            // Spans without cells are skipped.
            if (cell == ~0u) {
                continue;
            }

            const auto& c = field.cells[cell];

            layout.owners[source] = c.basin;
            layout.clearance[source] = c.lateral_clearance;
            layout.height_bounds[source] = {span.bottom, span.top};
            layout.ceilings[source] = span.ceiling.value_or(INFINITY);
            floors[source].island = c.basin;
            floors[source].island_clearance = c.lateral_clearance;
            layout.rooms[c.basin].push_back(source);
        }
    }
}

// Routes follow the same checked 3D graph, including portal crossings.
struct MedialDraw {
    const SpatialWatershed& field;            // The cells.
    RoomLayout& layout;                       // Receives the paths.
    std::vector<unsigned> point;              // Medial point of each cell.
    std::set<std::array<unsigned, 2>> edges;  // Drawn edges.
    std::vector<unsigned> parent;             // Search parent of each cell.

    // Returns the medial point of `cell`, adding it once.
    unsigned vertex(unsigned cell) {
        // Add each cell's point once.
        if (point[cell] == ~0u) {
            point[cell] = unsigned(layout.medial_points.size());
            layout.medial_points.push_back(field.cells[cell].position);
            layout.medial_owners.push_back(field.cells[cell].basin);
            layout.medial_display_offsets.push_back(0);
        }

        return point[cell];
    }

    // Adds the edge between points `a` and `b`, in order.
    void add_edge(unsigned a, unsigned b) {
        // Order the pair.
        if (a > b) {
            std::swap(a, b);
        }

        edges.insert({a, b});
    }

    // Draw basin `basin`'s paths from its seed to each of its portals.
    void draw_basin(unsigned basin) {
        const auto seed = field.basins[basin].seed_cell;

        layout.medial_centres.push_back(vertex(seed));
        std::queue<unsigned> queue;

        queue.push(seed);
        parent[seed] = seed;

        // Search outward from the seed.
        while (!queue.empty()) {
            const auto i = queue.front();

            queue.pop();

            // Each neighbour.
            for (auto j : field.neighbours(i)) {
                // Unvisited cells of the same basin.
                if (field.cells[j].basin == basin && parent[j] == ~0u) {
                    parent[j] = i;
                    queue.push(j);
                }
            }
        }

        // Draw a path to each of the basin's portals.
        for (const auto& portal : field.portals) {
            // Only its own portals with crossings.
            if ((portal.a != basin && portal.b != basin) || portal.crossings.empty()) {
                continue;
            }

            auto [from, to] = portal.crossings.front();
            unsigned end = field.cells[from].basin == basin ? from : to;

            // Unreached ends are skipped.
            if (parent[end] == ~0u) {
                continue;
            }

            // Walk back to the seed.
            while (end != seed) {
                const auto a = vertex(end);
                const auto b = vertex(parent[end]);

                add_edge(a, b);
                end = parent[end];
            }
        }
    }

    // Draw each portal's link.
    void draw_portals() {
        // Each portal.
        for (const auto& portal : field.portals) {
            // Only portals with a crossing.
            if (!portal.crossings.empty()) {
                auto [a, b] = portal.crossings.front();
                a = vertex(a);
                b = vertex(b);
                layout.medial_entrances.push_back(a);
                layout.medial_entrances.push_back(b);

                add_edge(a, b);
            }
        }
    }
};

// The offsets of shell `pass` around a cell, X outermost; later passes skip the centre.
std::vector<std::array<int, 3>> shell_offsets(unsigned pass) {
    std::vector<std::array<int, 3>> result;
    const int n = 2 * int(pass) + 1;

    // Each offset, Z fastest.
    for (int k = 0; k < n * n * n; ++k) {
        const int x = k / (n * n) - int(pass);
        const int y = k / n % n - int(pass);
        const int z = k % n - int(pass);

        // After the first pass only new offsets are tried.
        if (pass && !x && !y && !z) {
            continue;
        }

        result.push_back({x, y, z});
    }

    return result;
}

// Corner `corner` of a box of size `extent`: set bits pick the far side.
Float3 box_corner(Float3 extent, unsigned corner) {
    Float3 local{};

    // Per axis.
    for (unsigned k = 0; k < 3; ++k) {
        // Set bits pick the far side.
        if (corner & (1 << k)) {
            local[k] = extent[k];
        }
    }

    return local;
}

float surface_margin(const EnvironmentInfluence& box, Float3 p) {
    p = box.frame.to_local(p);
    return std::min(
        {p[0] - box.minimum[0],
         p[1] - box.minimum[1],
         p[2] - box.minimum[2],
         box.maximum[0] - p[0],
         box.maximum[1] - p[1],
         box.maximum[2] - p[2]}
    );
}

bool sees_surface(
    const Scene& scene,
    const Scene& collision,
    Float3 camera,
    const PlayableSurfaceSample& surface,
    float bias
) {
    // Trace to the actual hit and stop just short of it to avoid hitting the surface itself.
    const auto ray = add(surface.position, mul(camera, -1));
    const float distance = std::sqrt(dot(ray, ray));
    if (distance <= 2 * bias) {
        return true;
    }
    const auto direction = mul(ray, 1 / distance);
    return !scene.occluded(camera, direction, bias, distance - bias)
           && !collision.occluded(camera, direction, bias, distance - bias);
}

// Extend an existing influence over visible surfaces of its basin within a small apron.
// Its photograph and parallax box stay tied to the already fitted free space.
void fit_visible_reflection_surfaces(
    const SpatialPlacement& spatial,
    const Scene& scene,
    const Scene& collision,
    std::span<const EnvironmentProbe> captures,
    const BakeSettings& settings,
    std::span<EnvironmentInfluence> influences
) {
    constexpr float blend = .75f;
    constexpr float apron = 2.f;
    const std::vector<EnvironmentInfluence> original(influences.begin(), influences.end());
    const auto& volumes = spatial.reflection.volumes;
    std::vector<std::vector<std::size_t>> by_basin(spatial.field.basins.size());
    for (std::size_t i = 0; i < influences.size(); ++i) {
        by_basin[volumes[i].basin].push_back(i);
    }
    for (const auto& surface : spatial.surface_receivers) {
        if (surface.basin == ~0u) {
            continue;
        }
        const auto point = add(surface.position, mul(surface.normal, .5f));
        float best = -apron;
        auto selected = influences.size();
        for (const auto i : by_basin[surface.basin]) {
            if (surface_margin(original[i], point) < blend - apron) {
                continue;
            }
            const float margin = surface_margin(influences[i], point);
            if (margin > best) {
                best = margin;
                selected = i;
            }
        }
        if (selected == influences.size() || best >= blend) {
            continue;
        }
        auto& influence = influences[selected];
        if (!sees_surface(
                scene, collision, captures[influence.capture].position, surface, settings.ray_bias
            )) {
            continue;
        }
        const auto local = influence.frame.to_local(point);
        for (unsigned axis = 0; axis < 3; ++axis) {
            influence.minimum[axis] = std::min(influence.minimum[axis], local[axis] - blend);
            influence.maximum[axis] = std::max(influence.maximum[axis], local[axis] + blend);
        }
    }
    for (std::size_t i = 0; i < influences.size(); ++i) {
        auto& box = influences[i];
        if (box.minimum == original[i].minimum && box.maximum == original[i].maximum) {
            continue;
        }
        for (const auto& cell : spatial.field.cells) {
            constexpr float ownership_margin = .25f;
            if (cell.basin == volumes[i].basin
                || surface_margin(box, cell.position) < ownership_margin
                || surface_margin(original[i], cell.position) >= ownership_margin) {
                continue;
            }
            // Clip only the face needed to keep this cell outside strong foreign coverage.
            // Later clips can only shrink the box, so earlier ownership checks stay valid.
            const auto local = box.frame.to_local(cell.position);
            float best_cut = INFINITY;
            float* edge = nullptr;
            float limit = 0;
            for (unsigned axis = 0; axis < 3; ++axis) {
                const float lower = local[axis] - ownership_margin + .001f;
                const float upper = local[axis] + ownership_margin - .001f;
                if (lower <= original[i].minimum[axis] + .001f
                    && lower - box.minimum[axis] < best_cut) {
                    best_cut = lower - box.minimum[axis];
                    edge = &box.minimum[axis];
                    limit = std::min(lower, original[i].minimum[axis]);
                }
                if (upper >= original[i].maximum[axis] - .001f
                    && box.maximum[axis] - upper < best_cut) {
                    best_cut = box.maximum[axis] - upper;
                    edge = &box.maximum[axis];
                    limit = std::max(upper, original[i].maximum[axis]);
                }
            }
            if (edge) {
                *edge = limit;
            }
        }
    }
}

// Large influence boxes cannot always grow safely. Cover coherent missing patches with
// smaller influences that reuse the basin's capture and its original parallax proxy.
void fit_local_reflection_patches(
    const SpatialPlacement& spatial,
    const Scene& scene,
    const Scene& collision,
    std::span<const EnvironmentProbe> captures,
    std::span<const unsigned> capture,
    const BakeSettings& settings,
    std::vector<EnvironmentInfluence>& influences,
    std::vector<unsigned>& owners
) {
    constexpr float blend = .75f;
    constexpr unsigned maximum_patches = 128;

    struct Patch {
        Float3 minimum, maximum;
        unsigned basin, samples = 0;
        bool water = false;
    };

    std::map<std::array<int, 4>, Patch> patches;
    for (const auto& surface : spatial.surface_receivers) {
        if (surface.basin == ~0u) {
            continue;
        }
        const auto point = add(surface.position, mul(surface.normal, .5f));
        if (std::ranges::any_of(influences, [&](const auto& box) {
                return surface_margin(box, point) >= blend;
            })) {
            continue;
        }
        const auto& photo = captures[capture[surface.basin]];
        if (!sees_surface(scene, collision, photo.position, surface, settings.ray_bias)) {
            continue;
        }
        const std::array key{
            int(surface.basin),
            int(std::floor(point[0] / 2)),
            int(std::floor(point[1] / 2)),
            int(std::floor(point[2] / 2))
        };
        auto& patch = patches.try_emplace(key, Patch{point, point, surface.basin}).first->second;
        for (unsigned axis = 0; axis < 3; ++axis) {
            patch.minimum[axis] = std::min(patch.minimum[axis], point[axis]);
            patch.maximum[axis] = std::max(patch.maximum[axis], point[axis]);
        }
        ++patch.samples;
        patch.water |= surface.water;
    }
    std::vector<Patch> ranked;
    ranked.reserve(patches.size());
    for (const auto& [key, patch] : patches) {
        if (patch.samples >= 2 || patch.water) {
            ranked.push_back(patch);
        }
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const Patch& a, const Patch& b) {
        return std::pair{a.water, a.samples} > std::pair{b.water, b.samples};
    });
    const auto limit =
        std::min<std::size_t>(kEnvironmentProbeLimit, influences.size() + maximum_patches);
    for (const auto& patch : ranked) {
        if (influences.size() >= limit) {
            break;
        }
        if (std::ranges::any_of(influences, [&](const auto& region) {
                for (unsigned corner = 0; corner < 8; ++corner) {
                    Float3 p{};
                    for (unsigned axis = 0; axis < 3; ++axis) {
                        p[axis] = corner & (1u << axis) ? patch.maximum[axis] : patch.minimum[axis];
                    }
                    if (surface_margin(region, p) < blend) {
                        return false;
                    }
                }
                return true;
            })) {
            continue;
        }
        EnvironmentInfluence box;
        box.capture = capture[patch.basin];
        const auto& photo = captures[box.capture];
        box.projection =
            EnvironmentProjection{photo.frame, photo.projection_minimum, photo.projection_maximum};
        const auto crosses_basin = [&] {
            return std::ranges::any_of(spatial.field.cells, [&](const auto& cell) {
                return cell.basin != patch.basin && surface_margin(box, cell.position) >= .25f;
            });
        };
        // Leave room for receiver positions between the view-ray hits.
        constexpr float padded_blend = 1.375f;
        box.minimum = add(patch.minimum, {-padded_blend, -padded_blend, -padded_blend});
        box.maximum = add(patch.maximum, {padded_blend, padded_blend, padded_blend});
        if (crosses_basin()) {
            box.minimum = add(patch.minimum, {-blend, -blend, -blend});
            box.maximum = add(patch.maximum, {blend, blend, blend});
        }
        if (crosses_basin()) {
            continue;
        }
        influences.push_back(box);
        owners.push_back(patch.basin);
    }
}

// The inputs of capture placement besides the scenes and GI.
struct CaptureInputs {
    std::span<const EnvironmentFloorSample> floors;  // Source floors.
    const BakeSettings& settings;                    // Ray bias.
    const EnvironmentBakeSettings& options;          // Capture settings.
    const SpatialPlacement& spatial;                 // Basins and reflection volumes.
};

// Places one reflection capture per basin of a spatial placement.
struct CapturePlacer {
    // Borrows the prepared render and collision scenes and the GI field.
    CapturePlacer(
        const Scene& render,
        const Scene& geometry,
        std::span<const ProbeVolume> gi,
        const CaptureInputs& inputs,
        EnvironmentPlacementReport& report,
        const ProbeBricks* bricks,
        const ProbeVolume* captures
    )
        : scene(render),
          collision(geometry),
          lighting(gi, bricks, captures),
          field(inputs.spatial.field),
          plan(inputs.spatial.reflection),
          floors(inputs.floors),
          settings(inputs.settings),
          options(inputs.options),
          report(report),
          capture(field.basins.size(), ~0u) {}

    // Counts the floors and spaces of the report.
    void count_floors() {
        report.input_floors = unsigned(floors.size());

        // Count the playable floors.
        for (const auto& span : field.spans) {
            report.playable_floors += unsigned(span.sources.size());
        }

        report.rejected_floors = report.input_floors - report.playable_floors;
        report.spaces_before_merge = report.lighting_spaces = unsigned(field.basins.size());
        report.spaces.resize(field.basins.size());
    }

    // Place one capture per basin.
    void place_all() {
        std::vector<std::vector<unsigned>> cells(field.basins.size());

        // Group the cells by basin.
        for (unsigned i = 0; i < field.cells.size(); ++i) {
            cells[field.cells[i].basin].push_back(i);
        }

        // Place one capture per basin.
        for (unsigned basin = 0; basin < field.basins.size(); ++basin) {
            place_basin(basin, cells[basin]);
        }

        // Record each portal on both sides.
        for (const auto& portal : field.portals) {
            report.spaces[portal.a].neighbours.push_back(portal.b);
            report.spaces[portal.b].neighbours.push_back(portal.a);
        }
    }

    // Fit influence regions and report the final bounds.
    void add_influences(
        const SpatialPlacement& spatial, std::vector<EnvironmentInfluence>& influences
    ) {
        influences.clear();

        // Make an influence region for each volume.
        for (const auto& v : plan.volumes) {
            EnvironmentInfluence region;

            region.capture = capture[v.basin];
            region.frame = v.frame;
            region.minimum = v.frame.to_local(v.origin);
            region.maximum = add(region.minimum, v.extent);
            const auto& photo = captures[region.capture];

            region.projection = EnvironmentProjection{
                photo.frame, photo.projection_minimum, photo.projection_maximum
            };
            influences.push_back(region);
            report.influence_owners.push_back(v.basin);
        }

        fit_visible_reflection_surfaces(spatial, scene, collision, captures, settings, influences);
        fit_local_reflection_patches(
            spatial,
            scene,
            collision,
            captures,
            capture,
            settings,
            influences,
            report.influence_owners
        );
        for (const auto& region : influences) {
            const auto& photo = captures[region.capture];
            report.influence_captures.push_back(region.capture);
            EnvironmentProbe bounds;

            bounds.frame = region.frame;
            bounds.minimum = region.minimum;
            bounds.maximum = region.maximum;
            report.capture_bounds.push_back(bounds);
            bounds.frame = photo.frame;
            bounds.projection_minimum = photo.projection_minimum;
            bounds.projection_maximum = photo.projection_maximum;
            report.capture_projections.push_back(bounds);
        }

        report.unpruned_probes = unsigned(influences.size());
    }

    // Measure support at the shared surface receivers with the final reflection and GI fields.
    void report_surface_coverage(
        std::span<const PlayableSurfaceSample> surfaces,
        std::span<const EnvironmentInfluence> influences,
        const BakeExecution& execution
    ) {
        const profiling::Zone timing("Report reflection surface support");

        struct Counts {
            unsigned receivers = 0, reflection_misses = 0, gi_misses = 0, gi_sparse = 0;
        };

        constexpr std::size_t chunk_size = 256;
        std::vector<Counts> chunks((surfaces.size() + chunk_size - 1) / chunk_size);
        parallel_bake_indices(chunks.size(), execution, [&](std::size_t index) {
            auto& counts = chunks[index];
            for (const auto& surface : surfaces.subspan(
                     index * chunk_size, std::min(chunk_size, surfaces.size() - index * chunk_size)
                 )) {
                if (surface.basin == ~0u) {
                    continue;
                }
                ++counts.receivers;
                const auto receiver = add(surface.position, mul(surface.normal, .5f));
                counts.reflection_misses += std::ranges::none_of(influences, [&](const auto& box) {
                    return surface_margin(box, receiver) >= .75f;
                });
                const auto support =
                    lighting.support(surface.position, surface.normal, surface.view, options);
                counts.gi_misses += !support;
                counts.gi_sparse += support.has_value() && *support == 0;
            }
        });
        for (const auto& counts : chunks) {
            report.visible_surface_receivers += counts.receivers;
            report.visible_surface_reflection_misses += counts.reflection_misses;
            report.visible_surface_gi_misses += counts.gi_misses;
            report.visible_surface_gi_sparse += counts.gi_sparse;
        }
    }

    // Every cell must be covered.
    void check_coverage(const std::vector<EnvironmentInfluence>& influences) {
        std::vector<std::vector<unsigned>> by_basin(field.basins.size());
        for (unsigned i = 0; i < influences.size(); ++i) {
            by_basin[report.influence_owners[i]].push_back(i);
        }
        // Check each cell.
        for (const auto& cell : field.cells) {
            EnvironmentCoverageReceiver receiver;

            receiver.position = cell.position;

            // Each region.
            for (const auto i : by_basin[cell.basin]) {
                // Its basin's region that covers it.
                if (environment_probe_coverage(report.capture_bounds[i], cell.position) >= .2f) {
                    receiver.probes.push_back(influences[i].capture);
                }
            }

            // Cells without one are uncovered.
            if (receiver.probes.empty()) {
                report.uncovered.push_back(cell.position);
                report.uncovered_owners.push_back(cell.basin);
            }

            report.receivers.push_back(std::move(receiver));
            report.watershed.push_back({cell.position, cell.basin, cell.lateral_clearance, false});
        }

        report.validation_samples = unsigned(field.cells.size());

        // Every cell must be covered.
        if (!report.uncovered.empty()) {
            throw std::runtime_error("layered reflection cells have missing influence coverage");
        }
    }

    const Scene& scene;                              // Render geometry.
    const Scene& collision;                          // Collision geometry.
    const CaptureGi lighting;                        // GI at the captures.
    const SpatialWatershed& field;                   // Basins.
    const SpatialVolumePlan& plan;                   // Reflection volumes.
    std::span<const EnvironmentFloorSample> floors;  // Source floors.
    const BakeSettings& settings;                    // Ray bias.
    const EnvironmentBakeSettings& options;          // Capture settings.
    EnvironmentPlacementReport& report;              // Placement report.
    std::vector<EnvironmentProbe> captures;          // One per basin.
    std::vector<unsigned> capture;                   // Capture of each basin.

private:
    // Places the capture of `basin`, trying its cells `basin_cells` nearest the centre first.
    void place_basin(unsigned basin, const std::vector<unsigned>& basin_cells) {
        const auto& domain = field.basins[basin];
        const auto nearer = [&](unsigned a, unsigned b) {
            const auto da = add(field.cells[a].position, mul(domain.centre, -1));
            const auto db = add(field.cells[b].position, mul(domain.centre, -1));
            return dot(da, da) < dot(db, db);
        };
        // Most basin centres accept their nearest cell. Sort the full sequence only on retry.
        const auto nearest = std::min_element(basin_cells.begin(), basin_cells.end(), nearer);
        const auto first_camera =
            nearest == basin_cells.end() ? std::nullopt : camera_in_cell(*nearest, 0);
        unsigned selected = ~0u;
        Float3 camera;
        if (first_camera) {
            selected = *nearest;
            camera = *first_camera;
        } else {
            auto ordered = basin_cells;
            std::stable_sort(ordered.begin(), ordered.end(), nearer);
            std::tie(selected, camera) = choose_camera(basin, ordered);
        }

        EnvironmentProbe probe;

        probe.position = camera;
        const auto first =
            std::find_if(plan.volumes.begin(), plan.volumes.end(), [&](const auto& v) {
                return v.basin == basin;
            });

        // Each basin needs a volume.
        if (first == plan.volumes.end()) {
            throw std::runtime_error("layered basin has no influence volume");
        }

        probe.frame = first->frame;
        probe.minimum = probe.maximum = probe.frame.to_local(probe.position);
        grow_box(probe, basin);

        probe.projection_minimum = probe.minimum;
        probe.projection_maximum = probe.maximum;
        capture[basin] = unsigned(captures.size());
        captures.push_back(probe);
        report.capture_positions.push_back(probe.position);
        report.owners.push_back(basin);

        // Record underwater captures.
        if (domain.underwater) {
            report.submerged_captures.push_back(capture[basin]);
        }

        record_space(basin, probe, selected);
    }

    // True when a camera at `p` is clear of walls along each axis.
    [[nodiscard]] bool clear_camera(Float3 p) const {
        // Check each axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // Both directions.
            for (const float sign : {-1.f, 1.f}) {
                Float3 direction{};

                direction[axis] = sign;

                // A camera too close to a wall fails.
                if (scene.occluded(p, direction, settings.ray_bias, .2f)
                    || collision.occluded(p, direction, settings.ray_bias, .2f)) {
                    return false;
                }
            }
        }

        return true;
    }

    // Prefer an existing interior sample. Render/collision seams can require subcell relocation,
    // bounded to the cell footprint and checked free span. Returns the cell and camera.
    [[nodiscard]] std::pair<unsigned, Float3> choose_camera(
        unsigned basin, const std::vector<unsigned>& ordered
    ) const {
        const auto& domain = field.basins[basin];

        unsigned selected = ~0u;
        Float3 camera{};

        // Search a wider shell on the second pass.
        for (unsigned pass = 0; pass < 2 && selected == ~0u; ++pass) {
            // Try cells from the best first.
            for (auto i : ordered) {
                const auto found = camera_in_cell(i, pass);

                // Stop at the first choice.
                if (found) {
                    selected = i;
                    camera = *found;
                    break;
                }
            }
        }

        // A basin without a camera is an error.
        if (selected == ~0u) {
            throw std::runtime_error(
                std::format(
                    "layered basin {} has no render-clear capture position ({} cells)",
                    basin,
                    domain.cells
                )
            );
        }

        return {selected, camera};
    }

    // Returns the first clear camera in shell `pass` around cell `i`, inside its span and visible
    // from it.
    [[nodiscard]] std::optional<Float3> camera_in_cell(unsigned i, unsigned pass) const {
        const auto centre = field.cells[i].position;
        const auto& span = field.spans[field.cells[i].span];

        // Search the shell around the cell.
        for (const auto offset : shell_offsets(pass)) {
            const auto candidate = add(
                centre,
                Float3{float(offset[0]) * .5f, float(offset[1]) * .5f, float(offset[2]) * .25f}
            );

            // The candidate must stay inside its span.
            const float height = span.height(candidate);
            if (height <= span.bottom || height >= span.top) {
                continue;
            }

            const auto delta = add(candidate, mul(centre, -1));
            const float distance = std::sqrt(dot(delta, delta));

            // The candidate must be visible from the cell.
            if (distance > settings.ray_bias
                && collision
                       .occluded(centre, mul(delta, 1 / distance), settings.ray_bias, distance)) {
                continue;
            }

            // Take the first clear camera.
            if (clear_camera(candidate)) {
                return candidate;
            }
        }

        return std::nullopt;
    }

    // Grow the box over the basin's volumes.
    void grow_box(EnvironmentProbe& probe, unsigned basin) const {
        // Each volume.
        for (const auto& v : plan.volumes) {
            // Only its own.
            if (v.basin != basin) {
                continue;
            }

            // Each corner.
            for (unsigned corner = 0; corner < 8; ++corner) {
                const auto local = box_corner(v.extent, corner);
                const auto p = probe.frame.to_local(add(v.origin, v.frame.to_world(local)));

                // Grow the bounds per axis.
                for (unsigned k = 0; k < 3; ++k) {
                    probe.minimum[k] = std::min(probe.minimum[k], p[k] - .5f);
                    probe.maximum[k] = std::max(probe.maximum[k], p[k] + .5f);
                }
            }
        }
    }

    // Records the report space of `basin`, captured by `probe` from cell `selected`.
    void record_space(unsigned basin, const EnvironmentProbe& probe, unsigned selected) {
        const auto& domain = field.basins[basin];

        auto& space = report.spaces[basin];

        space.cells = domain.cells;
        space.minimum = domain.minimum;
        space.maximum = domain.maximum;
        space.underwater = domain.underwater;
        const auto& span = field.spans[field.cells[selected].span];

        space.sky_band = span.ceiling ? 0 : 1;
        space.authored_region = ~0u;  // No authored label defines a layered basin.
        space.light = lighting.sample(probe.position, {0, 0, 1}, {0, 0, 1}, options);

        // Spans with floors take their water height.
        if (!span.sources.empty()) {
            space.water_height = floors[span.sources.front()].water_height;
        }
    }
};

}  // namespace

std::vector<EnvironmentFloorSample> spherical_terrain_floors(
    const BakeScene& render, Float3 centre
) {
    BakeScene terrain;
    float radius = 0;
    for (const auto& triangle : render.triangles) {
        if (!triangle.terrain_prelighting) {
            continue;
        }
        BakeTriangle support{};
        support.vertices = triangle.vertices;
        terrain.triangles.push_back(support);
        for (auto vertex : triangle.vertices) {
            const auto delta = add(vertex, mul(centre, -1));
            radius = std::max(radius, std::sqrt(dot(delta, delta)));
        }
    }
    if (terrain.triangles.empty() || !std::isfinite(radius) || radius <= 0) {
        return {};
    }

    // Sample six cube faces to avoid the pole singularity of latitude bands.
    const Scene scene(terrain);
    const unsigned width = static_cast<unsigned>(std::clamp(std::ceil(radius), 2.f, 96.f));
    const float outside = radius + 1;
    std::vector<EnvironmentFloorSample> floors;
    for (unsigned face = 0; face < 6; ++face) {
        const unsigned axis = face / 2;
        for (unsigned sample = 0; sample < width * width; ++sample) {
            const unsigned x = sample % width;
            const unsigned y = sample / width;
            Float3 direction{};
            direction[axis] = face % 2 ? -1.f : 1.f;
            direction[(axis + 1) % 3] = 2 * (float(x) + .5f) / float(width) - 1;
            direction[(axis + 2) % 3] = 2 * (float(y) + .5f) / float(width) - 1;
            const auto up = unit(direction);
            const auto hit = scene.trace(add(centre, mul(up, outside)), mul(up, -1), 0, radius);
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                continue;
            }
            auto& floor = floors.emplace_back();
            floor.position = add(centre, mul(up, outside - hit.ray.tfar));
            floor.anchor = true;
        }
    }
    scene.check_error();
    return floors;
}

// NOLINTNEXTLINE(readability-function-size): public API shared by the baker, tools and tests.
SpatialPlacement build_spatial_placement(
    const BakeScene& geometry,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    const SpatialPlacementSettings& placement,
    const BakeExecution& execution
) {
    const profiling::Zone timing("Build spatial placement");
    SpatialPlacement result;
    const auto& [watershed, reflection_box_distance] = placement;

    result.air_height = settings.traversal.player_height * watershed.air_height_scale;
    const Scene scene(geometry);
    result.field = build_spatial_watershed(scene, floors, settings, watershed, execution);

    // Report tiled link storage.
    if (result.field.uses_tiled_links()) {
        log::info("layered placement: link records use tiled scratch storage");
    }

    log::info(
        "layered placement: {} cells, {} basins",
        result.field.cells.size(),
        result.field.basins.size()
    );
    if (!reflection_box_distance) {
        return result;
    }
    const SpatialVolumeFitData fit_data(result.field);
    if (reflection_box_distance) {
        const profiling::Zone phase("Fit reflection volumes");
        SpatialVolumeFitSettings reflection;
        reflection.maximum_extent = 2 * *reflection_box_distance;
        reflection.maximum_parts = 64;
        result.reflection = fit_spatial_volumes(fit_data, reflection, execution);
        const auto tops = spatial_reflection_coverage_tops(
            scene, result.field, settings.traversal.player_height * 12, settings.ray_bias, execution
        );
        extend_spatial_reflection_coverage(fit_data, result.reflection, tops, execution);
        check_reflection_fit(result);
    }

    return result;
}

RoomLayout spatial_floor_layout(
    const SpatialWatershed& field, std::vector<EnvironmentFloorSample>& floors
) {
    const profiling::Zone timing("Map floors and draw medial paths");
    RoomLayout layout;

    layout.owners.assign(floors.size(), ~0u);
    layout.clearance.resize(floors.size());
    layout.height_bounds.resize(floors.size());
    layout.ceilings.assign(floors.size(), INFINITY);
    layout.rooms.resize(field.basins.size());

    // Clear each floor's island.
    for (auto& floor : floors) {
        floor.island.reset();
    }

    assign_floor_cells(field, floors, layout);

    MedialDraw draw{
        field,
        layout,
        std::vector<unsigned>(field.cells.size(), ~0u),
        {},
        std::vector<unsigned>(field.cells.size(), ~0u)
    };

    // Draw each basin's paths.
    for (unsigned basin = 0; basin < field.basins.size(); ++basin) {
        draw.draw_basin(basin);
    }

    draw.draw_portals();
    layout.medial_edges.assign(draw.edges.begin(), draw.edges.end());

    return layout;
}

// NOLINTNEXTLINE(readability-function-size): nine inputs, a public API the baker and tests call
std::vector<EnvironmentProbe> place_spatial_environment_probes(
    const BakeScene& render,
    const BakeScene& geometry,
    std::span<const ProbeVolume> gi,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    const EnvironmentBakeSettings& options,
    const SpatialPlacement& spatial,
    EnvironmentPlacementReport& report,
    std::vector<EnvironmentInfluence>& influences,
    const ProbeBricks* bricks,
    const ProbeVolume* captures,
    const Scene* prepared_render,
    const BakeExecution& execution
) {
    report = {};
    report.layered_regions = true;

    // One photograph per basin must fit the budget.
    if (spatial.field.basins.size() > options.maximum_probes) {
        throw std::runtime_error("layered basins exceed reflection photograph budget");
    }

    std::optional<Scene> owned_render, owned_collision;
    if (!prepared_render) {
        owned_render
            .emplace(render, std::nullopt, SceneOptions{.prepare_emission_averages = false});
        prepared_render = &*owned_render;
    }
    const auto* collision = prepared_render;
    if (&geometry != &render) {
        owned_collision
            .emplace(geometry, std::nullopt, SceneOptions{.prepare_emission_averages = false});
        collision = &*owned_collision;
    }
    CapturePlacer placer(
        *prepared_render,
        *collision,
        gi,
        {floors, settings, options, spatial},
        report,
        bricks,
        captures
    );

    placer.count_floors();
    placer.place_all();
    placer.add_influences(spatial, influences);
    placer.report_surface_coverage(spatial.surface_receivers, influences, execution);
    placer.check_coverage(influences);
    report.coverage_hash = environment_capture_hash(placer.captures, 0, influences);
    placer.scene.check_error();
    placer.collision.check_error();

    return std::move(placer.captures);
}
}  // namespace openrac::lighting::bake_detail
