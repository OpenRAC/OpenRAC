// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Resolve the sparse and dense grids before the batch starts writing assets.

#include "enhanced/tools/baker/planning/batch_grids.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iomanip>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "common/log.h"
#include "common/profiler.h"
#include "enhanced/tools/baker/batch.h"
#include "enhanced/tools/baker/output/debug_preview.h"
#include "enhanced/tools/baker/output/environment_stage.h"
#include "enhanced/tools/baker/output/report.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/surface_apron.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/tools/baker/sources/interior_inputs.h"
#include "enhanced/tools/baker/sources/probe_fingerprint.h"
#include "enhanced/tools/baker/sources/probe_grid.h"

namespace fs = std::filesystem;

namespace openrac::lighting {
namespace {
// Dense names follow allocation order so registration can use the verified job count.
BatchJob& append_dense_job(
    std::vector<BatchJob>& jobs,
    ProbeGrid grid,
    BatchGridKind kind,
    std::vector<unsigned> islands = {}
) {
    const auto filename = std::format("region-{:03}.orpg", jobs.size() - 1);
    const auto path = jobs.front().path.parent_path() / filename;

    return jobs.emplace_back(BatchJob{path, std::move(grid), std::move(islands), kind});
}

// One source-of-truth floor partition, plus ownership of the final GI allocations.
void write_islands(
    const fs::path& directory,
    std::span<const EnvironmentFloorSample> floors,
    const bake_detail::SpatialWatershed& field,
    std::span<const BatchJob> jobs
) {
    std::ostringstream out;

    out << std::setprecision(9) << "{\"version\":1,\"method\":\"layered_watershed\",\"samples\":[";
    bool comma = false;

    // Write each island floor.
    for (const auto& floor : floors) {
        // Only floors on an island.
        if (!floor.island) {
            continue;
        }

        out << (comma ? ",[" : "[") << floor.position[0] << ',' << floor.position[1] << ','
            << floor.position[2] << ',' << *floor.island << ',' << floor.island_clearance << ','
            << (floor.swimming_surface && !floor.underwater ? "true" : "false") << ']';
        comma = true;
    }

    out << "],\"islands\":[";

    // Write each island's bounds.
    for (unsigned i = 0; i < field.basins.size(); ++i) {
        const auto& basin = field.basins[i];
        const auto lo = basin.minimum;
        const auto hi = basin.maximum;

        out << (i ? "," : "") << "{\"island_id\":" << i << ",\"cells\":" << basin.cells
            << ",\"minimum\":[" << lo[0] << ',' << lo[1] << ',' << lo[2] << "],\"maximum\":["
            << hi[0] << ',' << hi[1] << ',' << hi[2]
            << "],\"underwater\":" << (basin.underwater ? "true" : "false")
            << ",\"water_surface\":false}";
    }

    out << "],\"volumes\":{";

    // Write each volume's islands.
    for (unsigned i = 0; i < jobs.size(); ++i) {
        out << (i ? ",\"" : "\"") << jobs[i].path.filename().string() << "\":";
        out << '[';

        // Each island it covers.
        for (unsigned j = 0; j < jobs[i].islands.size(); ++j) {
            out << (j ? "," : "") << jobs[i].islands[j];
        }

        out << ']';
    }

    out << "}}\n";
    const auto written = write_stage_file(directory / "placement-islands.json", out.str());

    // A failed write is an error.
    if (!written) {
        throw std::runtime_error(written.error().message);
    }
}

// Allocation policy is level-local and participates in resume through the report identity.
bake_detail::ProbeDensitySettings density_settings(const json::Value& plan) {
    const auto& value = plan["adaptive_density"];
    bake_detail::ProbeDensitySettings settings;

    // Adaptive settings are optional.
    if (!value.is_null()) {
        // They need a switch and two error bounds.
        if (value["enabled"].type() != json::Value::Type::Bool
            || !value["relative_error"].is_number() || !value["absolute_error"].is_number()) {
            throw std::runtime_error("invalid adaptive probe settings");
        }

        settings.enabled = value["enabled"].boolean();
        settings.relative_error = float(value["relative_error"].number());
        settings.absolute_error = float(value["absolute_error"].number());
    }

    settings.validate();

    return settings;
}

// Reject malformed vector settings before any volume output is written.
template <std::size_t N>
std::array<float, N> plan_vector(const json::Value& value) {
    // A vector has its fixed size.
    if (!value.is_array() || value.items().size() != N) {
        throw std::runtime_error("invalid probe batch vector");
    }

    std::array<float, N> result{};

    // Each number must be finite.
    for (std::size_t i = 0; i < N; ++i) {
        // A non-finite number is a bad plan.
        if (!value[i].is_number() || !std::isfinite(value[i].number())) {
            throw std::runtime_error("nonfinite probe batch vector");
        }

        result[i] = static_cast<float>(value[i].number());
    }

    return result;
}

// Keeps exact repartitioned cell endpoints; ordinary authored plans still use world bounds.
ProbeGrid batch_region_grid(
    const BakeSceneExport& exported, const ProbeGrid& sparse, const json::Value& region
) {
    const auto spacing = plan_vector<3>(region["spacing"]);

    // Repartitioned grids already have integer coverage, so float ceil must not expand them again.
    if (region["lattice_bounds"].is_array()) {
        return lattice_probe_grid(
            exported, plan_vector<6>(region["lattice_bounds"]), spacing, sparse.map_resolution
        );
    }

    const auto bounds = plan_vector<6>(region["bounds"]);

    return bounded_probe_grid(
        exported,
        {bounds[0], bounds[1], bounds[2]},
        {bounds[3], bounds[4], bounds[5]},
        spacing,
        sparse.map_resolution
    );
}

// Optional allocation bounds leave transport geometry and cell-local visibility ranges unchanged.
ProbeGrid batch_coarse_grid(
    const BakeSceneExport& exported,
    const ProbeGrid& sparse,
    const json::Value& plan,
    const BakeSettings& settings
) {
    auto coarse = sparse;

    // Allocation can follow gameplay coverage while transport still sees the complete scene.
    if (!plan["coarse_bounds"].is_null()) {
        const auto bounds = plan_vector<6>(plan["coarse_bounds"]);

        coarse = bounded_probe_grid(
            exported,
            {bounds[0], bounds[1], bounds[2]},
            {bounds[3], bounds[4], bounds[5]},
            sparse.spacing,
            sparse.map_resolution
        );
        coarse.game_version = sparse.game_version;
        coarse.level = sparse.level;
        coarse.max_distance = sparse.max_distance;
        coarse.settings_hash = probe_bake_settings_hash(coarse, settings);
    }

    return coarse;
}

// Expand only automatic grids and fingerprint the final lattice used by transport.
DenseSurfaceGrowth fit_dense_jobs(
    std::span<BatchJob> jobs,
    const BakeScene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const ProbeBatchOptions& options,
    std::size_t maximum_probes
) {
    std::vector<DenseSurfaceGrid> grids;

    grids.reserve(jobs.size());

    // Check every job's grid and mark automatic ones.
    for (auto& job : jobs) {
        job.grid.validate();
        grids.push_back({job.grid, job.kind == BatchGridKind::Automatic});
    }

    const auto growth =
        extend_dense_surface_coverage(scene, floors, grids, maximum_probes, options.threads);

    // Hash and check every job's grid again after growth.
    for (auto& job : jobs) {
        job.grid.settings_hash = probe_bake_settings_hash(job.grid, options.settings);
        job.grid.validate();
    }

    return growth;
}

// Grows the bounds `lo` and `hi` over the world-space corners of the lattice of `grid`.
void grow_over_corners(const ProbeGrid& grid, Float3& lo, Float3& hi) {
    // Each corner.
    for (unsigned corner = 0; corner < 8; ++corner) {
        Float3 local{};

        // The corner's offset per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // The far side on this axis.
            if (corner & (1u << axis)) {
                local[axis] = grid.spacing[axis] * float(grid.dimensions[axis] - 1);
            }
        }

        const auto point = grid.frame.to_world(local);

        // Grow the bounds.
        for (unsigned axis = 0; axis < 3; ++axis) {
            lo[axis] = std::min(lo[axis], grid.origin[axis] + point[axis]);
            hi[axis] = std::max(hi[axis], grid.origin[axis] + point[axis]);
        }
    }
}

// Bound the coarse field around the final watershed lattices, including rotated grids.
ProbeGrid island_coarse_grid(
    const BakeSceneExport& exported,
    const ProbeGrid& sparse,
    const BakeSettings& settings,
    std::span<const BatchJob> dense_jobs,
    float padding
) {
    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    Float3 lo{kInfinity, kInfinity, kInfinity};
    Float3 hi{-kInfinity, -kInfinity, -kInfinity};

    // The bounds of every dense grid's corners.
    for (const auto& job : dense_jobs) {
        grow_over_corners(job.grid, lo, hi);
    }

    // Pad the bounds.
    for (unsigned axis = 0; axis < 3; ++axis) {
        lo[axis] -= padding;
        hi[axis] += padding;
    }

    auto coarse = bounded_probe_grid(exported, lo, hi, sparse.spacing, sparse.map_resolution);

    coarse.game_version = sparse.game_version;
    coarse.level = sparse.level;
    coarse.settings_hash = probe_bake_settings_hash(coarse, settings);

    return coarse;
}

constexpr std::size_t kMaximumRegions = 1024;  // runtime dense-region limit

// The inputs every step of planning the batch grids reads.
struct GridInputs {
    const BakeSceneExport& exported;   // The level's exported scene.
    const ProbeGrid& sparse;           // The level-wide sparse grid.
    const ProbeBatchOptions& options;  // The batch's options, plan and folders.
    const BakeExecution& execution;    // Workers for spatial placement.
    std::ostream& output;              // Progress messages.
};

// Parses the batch plan of `in`; throws when it is not version 1, is for another scene or has
// more than kMaximumRegions regions.
json::Value read_plan(const GridInputs& in) {
    json::Value plan;
    std::string error;

    // The plan must be version 1, for this scene, with at most 1024 regions.
    if (!json::parse(in.options.plan, plan, error) || plan["version"].number() != 1
        || plan["scene_hash"].string() != std::to_string(in.exported.scene_hash)
        || !plan["regions"].is_array() || plan["regions"].items().size() > kMaximumRegions) {
        throw std::runtime_error("invalid or stale probe batch plan: " + error);
    }

    return plan;
}

// True when island placement is on and the seed plan in the output folder has anchors.
bool has_anchored_islands(const json::Value& plan, const ProbeBatchOptions& options) {
    // Floor-anchor planning replaces automatic boxes when shared inference is available.
    bool anchored_islands = false;

    // Island placement needs the seed plan's anchors.
    if (plan["island_policy"]["enabled"].boolean()
        && fs::exists(options.output_directory / "seed-plan.json")) {
        const auto evidence = bake_json::document(options.output_directory / "seed-plan.json");

        const auto& anchors = evidence["floor_anchors"].is_array() ? evidence["floor_anchors"]
                                                                   : evidence["moby_seeds"];
        anchored_islands = !anchors.items().empty();
    }

    return anchored_islands;
}

// Returns the support triangles of the level's collision as a bake scene, or nothing when the
// level has no collision; throws when it cannot be loaded.
std::optional<BakeScene> support_collision(const fs::path& level) {
    // Receiver contacts follow the same gameplay collision as water reachability
    // and the debug picker, independently of decorative render-mesh detail.
    std::optional<BakeScene> collision;

    // The fit uses the collision when the level has it.
    if (fs::exists(level / "collision.glb")) {
        const auto triangles = load_coverage_collision(level);

        // Loading the collision must succeed.
        if (!triangles) {
            throw std::runtime_error(triangles.error().message);
        }

        collision.emplace();

        // Visibility uses only support triangles.
        for (const auto& triangle : *triangles) {
            // Copy each support triangle.
            if (triangle.support) {
                BakeTriangle solid;

                solid.vertices = triangle.vertices;
                collision->triangles.push_back(solid);
            }
        }
    }

    return collision;
}

// Reads the floors and builds the spatial placement, its room layout and its reports into
// `result`, under the `environment` settings.
void place_spatial(
    const GridInputs& in,
    const json::Value& plan,
    const EnvironmentBakeSettings& environment,
    BatchGridPlan& result
) {
    const auto& options = in.options;

    const auto& centre = in.exported.gravity_centre;
    result.floors = centre ? bake_detail::spherical_terrain_floors(in.exported.scene, *centre)
                           : read_environment_floors(
                                 options.output_directory,
                                 options.level_directory,
                                 options.settings.traversal,
                                 environment.require_full_coverage
                             );
    bake_detail::SpatialPlacementSettings placement;
    placement.watershed.gravity_centre = centre;
    if (centre) {
        placement.watershed.horizontal_step = 3;
    }
    const auto collision = support_collision(options.level_directory);
    const auto& policy = plan["island_policy"];

    if (policy["enabled"].boolean()) {
        placement.gi = bake_detail::SpatialGiFit{
            plan_vector<3>(policy["spacing"]),
            unsigned(policy["maximum_probes"].number(4096)),
            unsigned(policy["maximum_regions"].number(1024)),
        };
    }
    if (environment.uses_floor_placement()) {
        placement.reflection_box_distance = environment.box_distance;
    }
    const auto save_spatial_debug = [&](const bake_detail::SpatialPlacement& fitted) {
        // A failed debug write is only a warning.
        try {
            write_spatial_placement(options.output_directory, fitted);
        } catch (const std::exception& error) {
            log::warn("could not save layered watershed debug data: {}", error.what());
        }
    };
    result.spatial = bake_detail::build_spatial_placement(
        collision ? *collision : in.exported.scene,
        result.floors,
        options.settings,
        placement,
        in.execution,
        save_spatial_debug
    );
    result.layout = bake_detail::spatial_floor_layout(result.spatial->field, result.floors);
    write_medial_axis_report(options.output_directory, result.layout, result.floors);
    save_spatial_debug(*result.spatial);
}

// Places the floors and spatial watershed into `result` when the plan's regions, its anchored
// islands or the level's floor placement need them and the planning reports exist.
void place_when_needed(const GridInputs& in, const json::Value& plan, BatchGridPlan& result) {
    const auto& options = in.options;
    const auto environment =
        load_level_bake_profile(options.level_directory, options.level_overrides).environment;

    // Radial floors come from the terrain; planar floors need the gameplay reports.
    const bool spherical = in.exported.gravity_centre.has_value();
    const bool islands = spherical ? plan["island_policy"]["enabled"].boolean()
                                   : has_anchored_islands(plan, options);
    const bool needs_floors =
        islands || environment.uses_floor_placement() || !plan["regions"].items().empty();
    if (needs_floors
        && (spherical
            || (fs::exists(options.output_directory / "interior-inference.json")
                && fs::exists(options.output_directory / "seed-plan.json")))) {
        place_spatial(in, plan, environment, result);
    }
}

// Adds a dense job for each GI volume of the island placement `fit`, from the `sparse` grid.
void add_island_jobs(
    std::vector<BatchJob>& jobs, const ProbeGrid& sparse, const bake_detail::SpatialVolumePlan& fit
) {
    // One job per volume.
    for (const auto& allocation : fit.volumes) {
        auto grid = sparse;

        grid.origin = allocation.origin;
        grid.frame = allocation.frame;
        grid.spacing = fit.settings.spacing;
        grid.dimensions = allocation.dimensions;
        grid.max_distance =
            1.5f
            * std::sqrt(
                grid.spacing[0] * grid.spacing[0] + grid.spacing[1] * grid.spacing[1]
                + grid.spacing[2] * grid.spacing[2]
            );
        append_dense_job(jobs, std::move(grid), BatchGridKind::Automatic, {allocation.basin});
    }
}

// Adds a dense job for each region of `plan`; with `island_fit`, only the authored ones.
void add_region_jobs(
    const GridInputs& in, const json::Value& plan, bool island_fit, BatchGridPlan& result
) {
    // Add the plan's regions.
    for (const auto& region : plan["regions"].items()) {
        const bool authored = region["authored"].boolean();

        // With island placement only authored regions are added.
        if (island_fit && !authored) {
            continue;
        }

        auto grid = batch_region_grid(in.exported, in.sparse, region);

        // Automatic regions fit their room's floor.
        if (!result.floors.empty() && !authored) {
            grid = bake_detail::fit_room_grid(
                grid, in.exported.scene, result.floors, result.layout, result.density.enabled
            );
        }

        // A region needs its moment distance.
        if (!region["max_distance"].is_number()) {
            throw std::runtime_error("probe batch moment distance missing");
        }

        grid.max_distance = static_cast<float>(region["max_distance"].number());
        grid.game_version = in.sparse.game_version;
        grid.level = in.sparse.level;
        append_dense_job(
            result.jobs,
            std::move(grid),
            authored ? BatchGridKind::Authored : BatchGridKind::Automatic
        );
    }
}

// Grows the automatic `dense_jobs` over the surfaces visible from `floors`, each within
// `maximum_probes`, and reports the growth.
void grow_dense_jobs(
    const GridInputs& in,
    std::span<BatchJob> dense_jobs,
    std::span<const EnvironmentFloorSample> floors,
    std::size_t maximum_probes
) {
    const auto growth =
        fit_dense_jobs(dense_jobs, in.exported.scene, floors, in.options, maximum_probes);

    // Report dense growth.
    if (growth.grids) {
        in.output << "Dense GI surface coverage: extended " << growth.grids << " grids with "
                  << growth.probes << " additional probes\n";
    }
}

// Checks the island volumes `dense_jobs` against the region limit of `policy`, and bounds the
// `coarse` job around them when the policy asks for local coarse bounds.
void bound_islands(
    const GridInputs& in,
    const json::Value& policy,
    std::span<const BatchJob> dense_jobs,
    BatchJob& coarse
) {
    // Too many volumes for the configured limit is an error.
    if (dense_jobs.size() > static_cast<std::size_t>(policy["maximum_regions"].number())) {
        throw std::runtime_error("watershed GI volumes exceed the configured region limit");
    }

    // A local coarse grid covers only the dense regions.
    if (policy["coarse_bounds"].string() == "local_regions" && !dense_jobs.empty()) {
        coarse.grid = island_coarse_grid(
            in.exported,
            in.sparse,
            in.options.settings,
            dense_jobs,
            static_cast<float>(policy["coarse_padding"].number())
        );
    }
}

// Fits the plan's GI coverage hints in the regions left of `max_regions` and adds a dense job for
// each hint with a grid of at most `maximum_probes`.
void add_hint_jobs(
    const GridInputs& in,
    const json::Value& plan,
    std::size_t maximum_probes,
    std::size_t max_regions,
    BatchGridPlan& result
) {
    const auto dense = result.jobs.size() - 1;

    result.hints = fit_gi_hints(
        plan["coverage_hints"],
        in.options.level_directory,
        in.sparse,
        maximum_probes,
        max_regions - std::min(max_regions, dense)
    );

    // Each hint with a grid becomes a dense job.
    for (auto& hint : result.hints) {
        // Hints without a grid add nothing.
        if (hint.grid) {
            hint.grid->settings_hash = probe_bake_settings_hash(*hint.grid, in.options.settings);
            hint.asset = append_dense_job(result.jobs, *hint.grid, BatchGridKind::Hint).path;
        }
    }
}

// Plans the structure hints' grids in the regions left of `max_regions` and adds a dense job for
// each, of at most `maximum_probes`.
void add_structure_jobs(
    const GridInputs& in, std::size_t maximum_probes, std::size_t max_regions, BatchGridPlan& result
) {
    auto& jobs = result.jobs;
    auto& structures = result.structures;

    structures = plan_structure_hints(
        in.options.level_directory,
        in.options.level_overrides,
        in.sparse,
        max_regions - std::min(max_regions, jobs.size() - 1),
        in.output,
        static_cast<unsigned>(maximum_probes),
        in.execution,
        in.options.settings
    );

    // Each structure grid becomes a dense job.
    for (std::size_t index = 0; index < structures.grids.size(); ++index) {
        auto& structure = structures.grids[index];

        structure.grid.settings_hash =
            probe_bake_settings_hash(structure.grid, in.options.settings);
        auto& job = append_dense_job(jobs, structure.grid, BatchGridKind::Hint);

        job.structure = index;
        structure.asset = job.path;
    }
}

// Removes what is left of each job's outputs: a cut-off write when resuming. Throws when a fresh
// bake finds an output that already exists.
void clear_outputs(const std::vector<BatchJob>& jobs, bool resume) {
    // Remove any leftovers of each job's outputs.
    for (const auto& job : jobs) {
        // Each output form.
        for (const auto& suffix : {"", ".txt", ".tmp", ".txt.tmp"}) {
            const auto path = job.path.string() + suffix;

            // Nothing to remove.
            if (!fs::exists(path)) {
                continue;
            }

            // Resuming: a write that was cut off is thrown away; a finished grid is checked later.
            if (resume && std::string_view(suffix).ends_with(".tmp")) {
                fs::remove(path);
            } else if (!resume) {
                throw std::runtime_error("probe batch output already exists");
            }
        }
    }
}
}  // namespace

// Parse all grids first so bad metadata or existing outputs cannot produce a partial fresh bake.
BatchGridPlan plan_batch_grids(
    const BakeSceneExport& exported,
    const ProbeGrid& sparse,
    const ProbeBatchOptions& options,
    const BakeExecution& execution,
    std::ostream& output
) {
    BatchGridPlan result;
    const GridInputs in{exported, sparse, options, execution, output};

    auto& [jobs, floors, layout, spatial, hints, density, structures] = result;
    const profiling::Zone timing("Prepare batch grids");

    const auto plan = read_plan(in);
    auto coarse = batch_coarse_grid(exported, sparse, plan, options.settings);

    density = density_settings(plan);
    density.texture_format = options.settings.texture_format;
    place_when_needed(in, plan, result);

    jobs.push_back({options.output_directory / "sparse.orpg", std::move(coarse)});

    const auto& policy = plan["island_policy"];
    const auto* island_fit = policy["enabled"].boolean() && spatial ? &spatial->gi : nullptr;

    // Island placement turns each GI volume into a dense job.
    if (island_fit) {
        add_island_jobs(jobs, sparse, *island_fit);
    }

    add_region_jobs(in, plan, island_fit != nullptr, result);
    const auto maximum_probes = static_cast<std::size_t>(policy["maximum_probes"].number(4096));

    const auto max_regions =
        static_cast<std::size_t>(policy["maximum_regions"].number(kMaximumRegions));

    // Hints are appended later so they keep their explicit density and separate coverage report.
    const auto dense_jobs = std::span(jobs).subspan(1);

    // Radial grids already cover their local shell. The planar receiver pass uses world Z.
    const auto growth_floors = in.exported.gravity_centre
                                   ? std::span<const EnvironmentFloorSample>{}
                                   : std::span<const EnvironmentFloorSample>(floors);
    grow_dense_jobs(in, dense_jobs, growth_floors, maximum_probes);

    // Island volumes must fit the region limit.
    if (island_fit) {
        bound_islands(in, policy, dense_jobs, jobs.front());
    }

    add_hint_jobs(in, plan, maximum_probes, max_regions, result);
    add_structure_jobs(in, maximum_probes, max_regions, result);

    // Write the islands, or remove a stale file.
    if (spatial) {
        write_islands(options.output_directory, floors, spatial->field, jobs);
    } else {
        fs::remove(options.output_directory / "placement-islands.json");
    }

    clear_outputs(jobs, options.resume);

    return result;
}

// A grid a stopped bake already wrote, with its report: its bytes, or nothing when either file
// is missing.
}  // namespace openrac::lighting
