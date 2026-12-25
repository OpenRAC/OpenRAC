// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Place free GI captures on playable floors and visible surfaces.

#include "polaris/enhanced/tools/baker/planning/brick_placement.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/bake_transport.h"
#include "polaris/enhanced/lighting/probe_depth.h"
#include "polaris/enhanced/lighting/probe_texture_encode.h"
#include "polaris/enhanced/tools/baker/batch.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/planning/batch_grids.h"
#include "polaris/enhanced/tools/baker/planning/structure_hints.h"
#include "polaris/enhanced/tools/baker/planning/surface_apron.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/enhanced/tools/baker/sources/interior_sources.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"
#include "polaris/enhanced/tools/baker/sources/scene_geometry.h"

namespace openrac::lighting {
namespace {
namespace fs = std::filesystem;

// Match the shader's nonzero-radius criterion for the reference audit.
bool contributes(const BrickProbe& probe, Float3 p) {
    double distance = 0;

    for (unsigned i = 0; i < 3; ++i) {
        const double delta = double(probe.position[i]) - p[i];

        distance += delta * delta;
    }

    return distance < double(probe.radius) * probe.radius;
}

constexpr std::size_t kMaximumFreeProbes = 32'000;

// Quantize to one world unit and interleave the three signed coordinates.
std::uint64_t morton_key(Float3 position) {
    std::uint64_t key = 0;

    for (unsigned axis = 0; axis < 3; ++axis) {
        const auto coordinate = std::uint32_t(
            std::clamp(std::floor(position[axis]), -1048576.f, 1048575.f) + 1048576.f
        );

        for (unsigned bit = 0; bit < 21; ++bit) {
            key |= std::uint64_t((coordinate >> bit) & 1u) << (3 * bit + axis);
        }
    }

    return key;
}

// Reorder after transport so every capture retains its original ray seed and relocation.
void pack_spatially(ProbeVolume& captured, std::span<BrickProbe> probes, std::size_t offset) {
    std::vector<std::size_t> order(probes.size());

    std::iota(order.begin(), order.end(), 0);
    std::vector<std::uint64_t> keys;

    keys.reserve(probes.size());

    for (std::size_t i = 0; i < probes.size(); ++i) {
        keys.push_back(morton_key(bake_detail::add(probes[i].position, captured.probes[i].offset)));
    }

    std::ranges::stable_sort(order, [&](auto a, auto b) { return keys[a] < keys[b]; });
    auto packed = ProbeVolume::allocate(captured.grid);
    const auto texels = captured.grid.texels_per_probe();

    for (std::size_t i = 0; i < captured.probes.size(); ++i) {
        // Padded storage slots follow the real captures, retaining the original padding.
        const auto old = i < order.size() ? order[i] : i;

        packed.probes[i] = captured.probes[old];
        std::copy_n(
            captured.irradiance.begin() + old * texels,
            texels,
            packed.irradiance.begin() + i * texels
        );
        std::copy_n(
            captured.distance_moments.begin() + old * texels,
            texels,
            packed.distance_moments.begin() + i * texels
        );

        if (i < order.size()) {
            probes[old].tile = std::uint32_t(offset + i);
        }
    }

    captured = std::move(packed);
}

// Choose original floor witnesses, rather than their bucket centres, as capture positions.
std::vector<BrickProbe> place_free_probes(
    std::span<const BrickFloor> floors,
    const bake_detail::Scene& geometry,
    float multiplier,
    const std::optional<Float3>& gravity_centre
) {
    using namespace bake_detail;
    const profiling::Zone timing("Place floor probes");

    if (floors.empty() || !std::isfinite(multiplier) || multiplier <= 0 || multiplier > 4) {
        throw std::runtime_error(
            "free brick bake needs playable floors and a radius multiplier in (0, 4]"
        );
    }

    using Key = std::array<int, 5>;
    std::set<Key> occupied;
    std::vector<BrickProbe> probes;
    std::vector<BrickProbe> witnesses;

    for (const auto& floor : floors) {
        const int spacing = floor.clearance < 2.f ? 3 : (floor.clearance < 5.f ? 5 : 8);
        const float radius = std::clamp(float(spacing) * multiplier, .5f, 18.f);

        const auto key = [&](Float3 p, int step) {
            return Key{
                floor.basin,
                step,
                int(std::floor(p[0] / step)),
                int(std::floor(p[1] / step)),
                int(std::floor(p[2] / step))
            };
        };
        const auto up = receiver_up(floor.position, gravity_centre);
        auto p = add(floor.position, mul(up, .08f));
        const auto roof = geometry.trace(p, up, .02f, 4.5f).ray.tfar;

        if (roof < .75f) {
            continue;
        }

        p = add(p, mul(up, std::min(1.25f, roof * .45f)));
        witnesses.push_back({p, radius, 0});

        if (occupied.insert(key(p, spacing)).second) {
            probes.push_back({p, radius, 0});
        }

        if (!floor.swimming && roof >= 4.4f) {
            p = add(p, mul(up, 2.f));

            if (occupied.insert(key(p, 2 * spacing)).second) {
                probes.push_back({p, radius, 0});
            }
        }
    }

    // Index every probe's influence bounds, so a witness checks only nearby captures. Keep the
    // original witness order when adding missing coverage, and include each newly placed probe.
    using Cell = std::array<int, 3>;
    constexpr double cell_size = 16;

    const auto coordinate = [](double value) {
        return int(std::floor(value / cell_size));
    };
    std::map<Cell, std::vector<std::size_t>> support;

    const auto add_support = [&](std::size_t i) {
        const auto& probe = probes[i];
        Cell lower{}, upper{};

        for (unsigned axis = 0; axis < 3; ++axis) {
            lower[axis] = coordinate(double(probe.position[axis]) - probe.radius);
            upper[axis] = coordinate(double(probe.position[axis]) + probe.radius);
        }

        for (int z = lower[2]; z <= upper[2]; ++z) {
            for (int y = lower[1]; y <= upper[1]; ++y) {
                for (int x = lower[0]; x <= upper[0]; ++x) {
                    support[{x, y, z}].push_back(i);
                }
            }
        }
    };

    for (std::size_t i = 0; i < probes.size(); ++i) {
        add_support(i);
    }

    for (const auto& witness : witnesses) {
        const auto& p = witness.position;
        const auto found = support.find({coordinate(p[0]), coordinate(p[1]), coordinate(p[2])});

        if (found == support.end() || std::ranges::none_of(found->second, [&](std::size_t i) {
                return contributes(probes[i], p);
            })) {
            probes.push_back(witness);
            add_support(probes.size() - 1);
        }
    }

    geometry.check_error();

    return probes;
}

// Count a capture only when it has useful radial weight and a clear path on the lit side.
bool reaches_surface(
    const bake_detail::Scene& scene, const BrickProbe& probe, const PlayableSurfaceSample& surface
) {
    using namespace bake_detail;
    constexpr float bias = .025f;
    const auto delta = add(probe.position, mul(surface.position, -1));
    const float distance = std::sqrt(dot(delta, delta));
    const float support_radius = (surface.authored ? .65f : .85f) * probe.radius;

    return distance < support_radius && dot(delta, surface.normal) > 2 * bias
           && !scene.occluded(surface.position, mul(delta, 1 / distance), bias, distance - bias);
}

// Query the same spatial shortlist used at runtime before tracing visibility.
bool has_surface_support(
    const bake_detail::Scene& scene,
    const ProbeBricks& bricks,
    std::span<const BrickProbe> probes,
    const PlayableSurfaceSample& surface
) {
    std::array<std::uint32_t, kMaxExpandedBrickCandidates> storage;

    return std::ranges::any_of(bricks.candidate_ids(surface.position, storage), [&](auto id) {
        return reaches_surface(scene, probes[id], surface);
    });
}

// Keep the candidate in front of the receiver and away from the next surface along the ray.
std::optional<BrickProbe> surface_capture(
    const bake_detail::Scene& scene,
    const BakeSettings& settings,
    const bake_detail::PlacementDirections& directions,
    const PlayableSurfaceSample& surface,
    float radius
) {
    using namespace bake_detail;
    const bool distant = surface.view_distance > kSurfaceApronDistance;
    const float offset = std::min(surface.authored ? 4.f : (distant ? 3.f : 1.25f), radius * .5f);

    for (const auto direction : {surface.normal, surface.view}) {
        const float room = scene.trace(surface.position, direction, .025f, offset * 2).ray.tfar;
        const float clearance = room * .5f;
        const std::array distances{std::min(1.25f, clearance), clearance};

        const auto offsets =
            std::span(distances).subspan(surface.authored && distances[0] < clearance ? 0 : 1);

        // Check authored occupancy before a rejected capture can be shared by picked receivers.
        for (const float distance : offsets) {
            const BrickProbe candidate{
                add(surface.position, mul(direction, distance)), radius, 0, surface.authored
            };

            if (reaches_surface(scene, candidate, surface)
                && (!surface.authored
                    || !classify(scene, candidate.position, settings, directions).inside)) {
                return candidate;
            }
        }
    }

    return {};
}

// Seed visible gaps in the floor-based placement. Nearby receivers share a capture if they can see it.
void place_surface_probes(
    const bake_detail::Scene& scene,
    const BakeSettings& settings,
    std::span<const PlayableSurfaceSample> surfaces,
    float multiplier,
    std::vector<BrickProbe>& probes,
    FreeSurfaceReport& report,
    const BakeExecution& execution
) {
    const profiling::Zone timing("Place surface probes");

    using Cell = std::array<int, 3>;
    constexpr float cell_size = 8;
    const float local_radius = std::clamp(3 * multiplier, .5f, 4.f);

    const auto cell_at = [](Float3 position) {
        return Cell{
            int(std::floor(position[0] / cell_size)),
            int(std::floor(position[1] / cell_size)),
            int(std::floor(position[2] / cell_size))
        };
    };
    const auto initial_count = probes.size();
    ProbeBrickStats stats;

    const auto initial =
        probes.empty() ? ProbeBricks{} : build_probe_bricks(probes, 0, stats, true);
    std::vector<std::uint8_t> supported(surfaces.size());

    if (initial_count) {
        parallel_bake_indices(surfaces.size(), execution, [&](std::size_t i) {
            supported[i] = has_surface_support(scene, initial, probes, surfaces[i]);
            scene.check_error();
        });
    }

    std::map<Cell, std::vector<std::size_t>> added;
    const auto directions = bake_detail::placement_directions();

    for (std::size_t i = 0; i < surfaces.size(); ++i) {
        const auto& surface = surfaces[i];
        auto& coverage = report.for_surface(surface);

        ++coverage.samples;
        report.farthest_surface = std::max(report.farthest_surface, surface.view_distance);

        if (supported[i]) {
            continue;
        }

        ++coverage.missing_before;

        if (probes.size() == kMaximumFreeProbes) {
            continue;
        }

        const auto nearby = added.find(cell_at(surface.position));

        if (nearby != added.end() && std::ranges::any_of(nearby->second, [&](auto i) {
                return reaches_surface(scene, probes[i], surface);
            })) {
            continue;
        }

        // Far walls subtend less screen area. Share captures over wider spans of those walls.
        const bool distant = surface.view_distance > kSurfaceApronDistance;

        const float automatic_radius =
            distant ? std::clamp(.1f * surface.view_distance * multiplier, 12.f, 24.f)
                    : local_radius;
        const float radius = surface.authored ? 8.f : automatic_radius;
        const auto capture = surface_capture(scene, settings, directions, surface, radius);

        if (!capture) {
            continue;
        }

        // Record every cell the new capture can affect, so each receiver queries a single cell.
        const Float3 extent{radius, radius, radius};

        const auto lower =
            cell_at(bake_detail::add(capture->position, bake_detail::mul(extent, -1)));
        const auto upper = cell_at(bake_detail::add(capture->position, extent));

        for (int z = lower[2]; z <= upper[2]; ++z) {
            for (int y = lower[1]; y <= upper[1]; ++y) {
                for (int x = lower[0]; x <= upper[0]; ++x) {
                    added[{x, y, z}].push_back(probes.size());
                }
            }
        }

        probes.push_back(*capture);
        report.distant_added += distant && !surface.cutscene;
        report.cutscene_added += surface.cutscene;
    }

    report.added = probes.size() - initial_count;
}

// Restore the quality overrides supported by the native cache and verify them against its grid.
void apply_base_bake_settings(
    const fs::path& root, const ProbeVolume& base, BakeSettings& settings
) {
    auto path = root / "openrac-bake.json";

    if (!fs::is_regular_file(path)) {
        path = root / "openrac-bake.partial.json";
    }

    const auto stamp = fs::exists(path) ? bake_json::document(path) : json::Value{};
    const auto& profile = stamp["profile"];

    if (profile.is_object()) {
        const double rays = profile["rays"].number(settings.rays_per_probe);
        const double bounces = profile["bounces"].number(settings.bounces);

        if (!(rays >= 1 && rays <= std::numeric_limits<std::uint32_t>::max())
            || !(bounces >= 0 && bounces <= 64) || std::trunc(rays) != rays
            || std::trunc(bounces) != bounces) {
            throw std::runtime_error("invalid sampling settings in the base bake stamp");
        }

        settings.rays_per_probe = static_cast<std::uint32_t>(rays);
        settings.bounces = static_cast<std::uint32_t>(bounces);
        settings.adaptive_rays = profile["adaptive_rays"].boolean(settings.adaptive_rays);
    }

    settings.texture_format = base.colour_format;

    if (probe_bake_settings_hash(base.grid, settings) != base.grid.settings_hash) {
        throw std::runtime_error("base bake settings cannot be reproduced; prepare lighting again");
    }
}

// Read the optional camera positions retained by the level exporter.
std::vector<Float3> read_cutscene_cameras(const fs::path& level) {
    const auto path = level / "bake-inputs/cutscene-cameras.json";

    if (!fs::is_regular_file(path)) {
        return {};
    }

    const auto data = bake_json::document(path);

    if (!data["positions"].is_array()) {
        throw std::runtime_error("missing cutscene camera positions in " + path.string());
    }

    std::vector<Float3> positions;

    for (const auto& row : data["positions"].items()) {
        if (!row.is_array() || row.items().size() != 3) {
            throw std::runtime_error("invalid cutscene camera position in " + path.string());
        }

        Float3 position{};

        for (unsigned axis = 0; axis < position.size(); ++axis) {
            const double coordinate = row[axis].number();

            if (!row[axis].is_number() || !std::isfinite(coordinate)
                || std::abs(coordinate) >= 100'000) {
                throw std::runtime_error("invalid cutscene camera coordinate in " + path.string());
            }

            position[axis] = float(coordinate);
        }

        positions.push_back(position);
    }

    return positions;
}

}  // namespace

SurfaceCoverage& FreeSurfaceReport::for_surface(const PlayableSurfaceSample& surface) {
    if (surface.authored) {
        return authored;
    }

    if (surface.cutscene) {
        return cutscene;
    }

    if (surface.water) {
        return water;
    }

    if (surface.view_distance > 0) {
        return distant;
    }

    const float facing_up =
        bake_detail::dot(surface.normal, receiver_up(surface.position, gravity_centre));

    if (facing_up > .65f) {
        return floors;
    }

    if (facing_up < -.65f) {
        return ceilings;
    }

    return walls;
}

std::vector<BrickFloor> brick_floors(const fs::path& root) {
    const auto path = root / "placement-islands.json";

    if (!fs::is_regular_file(path)) {
        return {};
    }

    const auto placement = bake_json::document(path);
    std::vector<BrickFloor> floors;

    for (const auto& row : placement["samples"].items()) {
        if (!row.is_array() || row.items().size() < 6) {
            throw std::runtime_error("invalid playable floor for brick bake");
        }

        Float3 p{};

        for (unsigned a = 0; a < 3; ++a) {
            p[a] = float(row[a].number());

            if (!row[a].is_number() || !std::isfinite(p[a]) || std::abs(p[a]) > 100'000.f) {
                throw std::runtime_error("invalid playable floor coordinates");
            }
        }

        floors.push_back({p, int(row[3].number()), float(row[4].number()), row[5].boolean()});
    }

    return floors;
}

std::vector<BrickFloor> brick_floors(std::span<const EnvironmentFloorSample> floors) {
    std::vector<BrickFloor> result;

    result.reserve(floors.size());

    for (const auto& floor : floors) {
        if (!floor.island) {
            continue;
        }

        if (!std::ranges::all_of(floor.position, [](float x) {
                return std::isfinite(x) && std::abs(x) < 100'000.f;
            })) {
            throw std::runtime_error("invalid playable floor coordinates");
        }

        result.push_back(
            {floor.position,
             int(*floor.island),
             floor.island_clearance,
             floor.swimming_surface && !floor.underwater}
        );
    }

    return result;
}

// Bake the floor and surface positions, then measure the surviving relocated captures.
std::vector<BrickProbe> bake_free_captures(
    std::span<const BrickFloor> floors,
    const fs::path& level_path,
    const fs::path& root,
    std::vector<ProbeVolume>& volumes,
    float radius_multiplier,
    FreeSurfaceReport& report,
    ProbeBricks& lookup,
    ProbeBrickStats& stats,
    bool automatic,
    BakeExecution execution,
    const fs::path& overrides,
    std::span<const BrickProbe> authored_positions,
    std::span<const PlayableSurfaceSample> authored_surfaces,
    const PreparedProbeBatch* batch
) {
    const profiling::Zone timing("Place and bake free probes");
    bool render_picks = has_structure_render_picks(level_path);
    const auto camera_positions = read_cutscene_cameras(level_path);

    if (automatic && floors.empty() && !render_picks && camera_positions.empty()
        && authored_positions.empty() && authored_surfaces.empty()) {
        return {};
    }

    auto profile = load_level_bake_profile(level_path, overrides);
    auto settings = batch ? batch->options.settings : profile.activation.bake;

    if (batch) {
        settings.texture_format = volumes.front().colour_format;

        if (probe_bake_settings_hash(volumes.front().grid, settings)
            != volumes.front().grid.settings_hash) {
            throw std::runtime_error(
                "base bake settings cannot be reproduced; prepare lighting again"
            );
        }
    } else {
        apply_base_bake_settings(root, volumes.front(), settings);
    }

    std::vector<RenderPrimitiveRange> primitives;
    const bool reuse_export = batch && !render_picks;
    std::optional<BakeSceneExport> owned_export;

    if (!reuse_export) {
        scene::LevelData level;
        std::string error;

        if (render_picks || !overrides.empty()) {
            level = load_bake_scene_level(level_path, overrides);
        } else if (!scene::load_level(level_path, level, error)) {
            throw std::runtime_error(error);
        }

        owned_export = export_probe_scene(
            level,
            batch ? batch->options.light_set : profile.activation.light_set,
            profile.activation.environment,
            true,
            render_picks ? &primitives : nullptr
        );
        const auto interiors = apply_interior_sources(level, owned_export->scene);

        if (!interiors) {
            throw std::runtime_error(interiors.error().message);
        }
    }

    const auto& exported = reuse_export ? batch->exported : *owned_export;

    if (exported.scene_hash != volumes.front().grid.scene_hash) {
        throw std::runtime_error("free brick bake requires a matching level export");
    }

    report.gravity_centre = exported.gravity_centre;
    std::optional<bake_detail::Scene> owned_geometry;
    const auto* geometry_view = reuse_export && batch->baker ? &batch->baker->geometry() : nullptr;

    if (!geometry_view) {
        owned_geometry.emplace(
            exported.scene,
            std::nullopt,
            bake_detail::SceneOptions{
                .threads = execution.threads,
                .pool = execution.pool,
                .prepare_emission_averages = false
            }
        );
        geometry_view = &*owned_geometry;
    }

    const auto& geometry = *geometry_view;

    auto probes =
        floors.empty()
            ? std::vector<BrickProbe>{}
            : place_free_probes(floors, geometry, radius_multiplier, exported.gravity_centre);
    const auto first_authored = probes.size();
    // Existing authored volumes are placement witnesses in the same free capture atlas.
    const auto directions = bake_detail::placement_directions();

    for (const auto& probe : authored_positions) {
        if (probes.size() >= kMaximumFreeProbes) {
            break;
        }

        if (!bake_detail::classify(geometry, probe.position, settings, directions).inside) {
            probes.push_back(probe);
        }
    }

    if (probes.size() > kMaximumFreeProbes) {
        if (automatic) {
            return {};
        }

        throw std::runtime_error("unsupported free probe placement count");
    }

    std::vector<EnvironmentFloorSample> surface_floors;

    surface_floors.reserve(floors.size());

    for (const auto& floor : floors) {
        EnvironmentFloorSample sample{};

        sample.position = floor.position;

        if (floor.basin >= 0) {
            sample.island = unsigned(floor.basin);
        }

        surface_floors.push_back(std::move(sample));
    }

    const auto water = water_receivers(level_path);

    auto surfaces = render_picks ? sample_structure_render_picks(
                                       level_path, exported.scene, primitives, !overrides.empty()
                                   )
                                 : std::vector<PlayableSurfaceSample>{};

    if (!overrides.empty() && surfaces.empty()) {
        render_picks = false;
    }

    // Collision hints identify reachable air, but their triangle centres can miss
    // detailed render surfaces, especially inside flying levels.
    if (first_authored < probes.size() && !structure_hints_hash(level_path).empty()) {
        auto structure_surfaces =
            sample_structure_surfaces(geometry, std::span(probes).subspan(first_authored));
        surfaces.insert(surfaces.end(), structure_surfaces.begin(), structure_surfaces.end());
    }

    surfaces.insert(surfaces.end(), authored_surfaces.begin(), authored_surfaces.end());

    if (reuse_export && batch->plan.spatial && !exported.gravity_centre
        && !batch->plan.floors.empty()) {
        // The planar reflection planner already traced these floors. The registered GI floors
        // retain only witnesses with an assigned island; basin is part of the receiver key.
        for (const auto& sample : batch->plan.spatial->surface_receivers) {
            if (sample.basin != ~0u) {
                surfaces.push_back(sample);
            }
        }
    } else {
        const auto playable = sample_playable_surfaces(
            geometry, water, surface_floors, execution, exported.gravity_centre
        );
        surfaces.insert(surfaces.end(), playable.begin(), playable.end());
    }

    const auto cameras = select_cutscene_viewpoints(geometry, camera_positions);

    report.cutscene_views = cameras.size();
    const auto visible = sample_visible_surfaces(
        geometry, water, surface_floors, execution, cameras, exported.gravity_centre
    );
    surfaces.insert(surfaces.end(), visible.begin(), visible.end());
    place_surface_probes(
        geometry, settings, surfaces, radius_multiplier, probes, report, execution
    );

    if (probes.empty()) {
        if (automatic && !render_picks) {
            return {};
        }

        throw std::runtime_error("structure render picks did not produce any free probes");
    }

    auto grid = volumes.front().grid;

    grid.origin = {};
    grid.frame = {};
    grid.spacing = {4, 4, 4};
    grid.max_distance = 24.f;
    grid.dimensions = {std::max(2u, unsigned((probes.size() + 3) / 4)), 2, 2};
    grid.settings_hash = probe_bake_settings_hash(grid, settings);
    std::vector<Float3> positions;

    positions.reserve(grid.probe_count());

    for (const auto& probe : probes) {
        positions.push_back(probe.position);
    }

    positions.resize(grid.probe_count(), positions.back());
    const std::function<void(std::size_t, std::size_t)> no_progress;
    const auto& progress = batch ? batch->free_progress : no_progress;

    auto captured = reuse_export && batch->baker
                        ? batch->baker->bake(grid, progress, execution.threads, positions)
                        : ProbeBaker(exported.scene, settings, execution.threads, execution.pool)
                              .bake(grid, progress, execution.threads, positions);
    std::size_t offset = 0;

    for (const auto& volume : volumes) {
        offset += volume.atlas_capacity();
    }

    pack_spatially(captured, probes, offset);
    auto encoded = encode_baked_probes(
        captured, settings.texture_format, execution, volumes.front().depth_format
    );
    auto decoded = decode_gpu_probes(std::move(encoded));

    for (std::size_t i = 0; i < probes.size(); ++i) {
        const auto& capture = decoded.probes[probes[i].tile - offset];

        for (unsigned axis = 0; axis < 3; ++axis) {
            probes[i].position[axis] += capture.offset[axis];
        }
    }

    std::erase_if(probes, [&](const auto& probe) {
        return !decoded.probes[probe.tile - offset].valid;
    });

    if (probes.empty() && automatic && !render_picks) {
        return {};
    }

    std::vector<BrickReceiver> receivers;

    receivers.reserve(surfaces.size());

    for (const auto& surface : surfaces) {
        receivers.push_back({surface.position, surface.normal});
    }

    const auto occlusion = bake_probe_occlusion_bounds(decoded);
    const auto lighting = decode_probes(decoded.gpu_bytes);

    BrickSelection selection{
        receivers, [&](const BrickProbe& probe, const BrickReceiver& receiver) {
            return reaches_surface(
                geometry, probe, {receiver.position, receiver.normal, receiver.normal, 0}
            );
        }
    };

    if (!occlusion.empty()) {
        selection.occluded = [&](const BrickProbe& probe, Float3 lower, Float3 upper) {
            return probe_box_occluded(occlusion[probe.tile - offset], probe.position, lower, upper);
        };
    }

    selection.lighting = [&](const BrickProbe& probe, const BrickReceiver& receiver) {
        const auto biased =
            bake_detail::add(receiver.position, bake_detail::mul(receiver.normal, .02f));
        return sample_brick_contribution(
            lighting, probe.tile - offset, probe, receiver.position, receiver.normal, biased
        );
    };
    selection.parallel = [&](std::size_t count, const std::function<void(std::size_t)>& task) {
        parallel_bake_indices(count, execution, [&](std::size_t index) {
            task(index);
            geometry.check_error();
        });
    };
    lookup = build_probe_bricks(probes, 0, stats, true, selection);
    {
        const profiling::Zone audit_timing("Audit free probe surface support");

        for (const auto& surface : surfaces) {
            auto& coverage = report.for_surface(surface);

            coverage.missing_after += !has_surface_support(geometry, lookup, probes, surface);
        }
    }
    geometry.check_error();

    if (render_picks && report.authored.samples == report.authored.missing_after) {
        throw std::runtime_error("structure render picks have no surviving probe coverage");
    }

    lookup.sort_by_tile();
    std::ranges::stable_sort(probes, {}, &BrickProbe::tile);
    volumes.push_back(std::move(decoded));

    return probes;
}

std::size_t audit_brick_floors(
    const ProbeBricks& bricks,
    std::span<const BrickProbe> probes,
    std::span<const BrickFloor> floors,
    const std::optional<Float3>& gravity_centre
) {
    std::size_t uncovered = 0, row = 0;

    for (const auto& floor : floors) {
        const auto up = receiver_up(floor.position, gravity_centre);

        for (float height : {.5f, 1.25f, 3.25f}) {
            const auto point = bake_detail::add(floor.position, bake_detail::mul(up, height));
            bool incomplete = false;
            const auto candidates = bricks.candidates(point, nullptr, &incomplete);

            const auto count = std::ranges::count_if(candidates, [&](auto id) {
                return contributes(probes[id], point);
            });
            uncovered += bricks.spatial_coverage(point) <= 0 || (!incomplete && count == 0);

            if (!incomplete && row % 13 == 0
                && count != std::ranges::count_if(probes, [&](const auto& probe) {
                       return contributes(probe, point);
                   })) {
                throw std::runtime_error("brick floor audit missed a nonzero contributor");
            }
        }

        ++row;
    }

    return uncovered;
}
}  // namespace openrac::lighting
