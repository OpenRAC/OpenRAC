// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Resolve the sparse and dense grids before the batch starts writing assets.

#include "polaris/enhanced/tools/baker/planning/batch_grids.h"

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
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/tools/baker/batch.h"
#include "polaris/enhanced/tools/baker/output/debug_preview.h"
#include "polaris/enhanced/tools/baker/output/environment_stage.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/output/report_storage.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/planning/surface_apron.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"
#include "polaris/enhanced/tools/baker/sources/probe_grid.h"

namespace fs = std::filesystem;

namespace openrac::lighting {
namespace {
// Explicit bounding grids are placement guidance. Their probes join the free capture list.
void append_guidance(
    const ProbeGrid& grid,
    std::vector<BrickProbe>& positions,
    std::span<const std::uint8_t> mask = {}
) {
    ProbeVolume volume;

    volume.grid = grid;
    volume.probes.resize(grid.probe_count());
    const float radius = std::clamp(1.6f * *std::ranges::max_element(grid.spacing), .5f, 18.f);

    for (std::size_t i = 0; i < volume.probes.size(); ++i) {
        if (mask.empty() || mask[i]) {
            positions.push_back({volume.position(i), radius, 0, true});
        }
    }
}

// One source-of-truth floor partition, plus ownership of the final GI allocations.
void write_islands(
    const fs::path& directory,
    std::span<const EnvironmentFloorSample> floors,
    const bake_detail::SpatialWatershed& field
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

    out << "],\"volumes\":{\"sparse.orpg\":[]}}\n";
    const auto written = write_stage_file(directory / "placement-islands.json", out.str());

    // A failed write is an error.
    if (!written) {
        throw std::runtime_error(written.error().message);
    }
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
    const GridInputs& in, const EnvironmentBakeSettings& environment, BatchGridPlan& result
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

    if (environment.uses_floor_placement()) {
        placement.reflection_box_distance = environment.box_distance;
    }

    const auto save_spatial_debug = [&](const bake_detail::SpatialPlacement& fitted) {
        const profiling::Zone timing("Write spatial placement report");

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
        in.execution
    );
    const auto layout = bake_detail::spatial_floor_layout(result.spatial->field, result.floors);

    write_medial_axis_report(options.output_directory, layout, result.floors);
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
            || (report_exists(options.output_directory / "interior-inference.json")
                && fs::exists(options.output_directory / "seed-plan.json")))) {
        place_spatial(in, environment, result);
    }
}

// Authored regions supplied by a profile or an explicit client seed the free capture field.
std::size_t add_region_guidance(
    const GridInputs& in, const json::Value& plan, BatchGridPlan& result
) {
    std::size_t count = 0;

    for (const auto& region : plan["regions"].items()) {
        if (in.options.register_outputs && !region["authored"].boolean()) {
            continue;
        }

        auto grid = batch_region_grid(in.exported, in.sparse, region);

        if (!region["max_distance"].is_number()) {
            throw std::runtime_error("probe batch moment distance missing");
        }

        grid.max_distance = static_cast<float>(region["max_distance"].number());
        grid.game_version = in.sparse.game_version;
        grid.level = in.sparse.level;
        grid.validate();
        append_guidance(grid, result.authored_positions);
        ++count;
    }

    return count;
}

std::size_t add_hint_guidance(
    const GridInputs& in,
    const json::Value& plan,
    std::size_t maximum_probes,
    std::size_t available_regions,
    BatchGridPlan& result
) {
    result.hints = fit_gi_hints(
        plan["coverage_hints"],
        in.options.level_directory,
        in.sparse,
        maximum_probes,
        available_regions
    );
    std::size_t count = 0;

    for (const auto& hint : result.hints) {
        if (hint.grid) {
            append_guidance(*hint.grid, result.authored_positions);
            ++count;
        }

        for (const auto& sample : hint.samples) {
            result.authored_surfaces.push_back(
                {sample.position, sample.normal, sample.normal, 0, false, 0, false, true}
            );
        }
    }

    return count;
}

void add_structure_guidance(
    const GridInputs& in,
    std::size_t maximum_probes,
    std::size_t available_regions,
    BatchGridPlan& result
) {
    result.structures = plan_structure_hints(
        in.options.level_directory,
        in.options.level_overrides,
        in.sparse,
        available_regions,
        in.output,
        static_cast<unsigned>(maximum_probes),
        in.execution,
        in.options.settings
    );

    for (const auto& structure : result.structures.grids) {
        append_guidance(structure.grid, result.authored_positions, structure.mask);
    }

    for (const auto& sample : result.structures.receivers) {
        result.authored_surfaces.push_back(
            {sample.position, sample.normal, sample.normal, 0, false, 0, false, true}
        );
    }
}

// A fresh bake never overwrites an existing asset. On resume, discard obsolete grid outputs
// so reflection hashes and the registry cannot retain a former regional field.
void clear_outputs(const BatchJob& sparse, bool resume) {
    for (const auto& suffix : {"", ".txt", ".tmp", ".txt.tmp"}) {
        const auto path = sparse.path.string() + suffix;

        if (!fs::exists(path)) {
            continue;
        }

        if (!resume) {
            throw std::runtime_error("probe batch output already exists");
        }

        if (std::string_view(suffix).ends_with(".tmp")) {
            fs::remove(path);
        }
    }

    for (const auto& entry : fs::directory_iterator(sparse.path.parent_path())) {
        const auto name = entry.path().filename().string();

        if (!entry.is_regular_file() || !name.starts_with("region-")) {
            continue;
        }

        const auto dot = name.find('.', 7);

        if (dot == std::string::npos || dot == 7) {
            continue;
        }

        const auto number = std::string_view(name).substr(7, dot - 7);
        const auto suffix = std::string_view(name).substr(dot);

        if (!std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }

        if (suffix != ".orpg" && suffix != ".orpg.txt" && suffix != ".orpg.tmp"
            && suffix != ".orpg.txt.tmp") {
            continue;
        }

        if (!resume) {
            throw std::runtime_error("legacy probe batch output already exists");
        }

        fs::remove(entry.path());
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

    const profiling::Zone timing("Prepare free probe plan");
    const auto plan = read_plan(in);

    result.sparse =
        {options.output_directory / "sparse.orpg",
         batch_coarse_grid(exported, sparse, plan, options.settings)};
    place_when_needed(in, plan, result);

    const auto& policy = plan["island_policy"];
    const auto maximum_probes = static_cast<std::size_t>(policy["maximum_probes"].number(4096));

    const auto max_regions =
        static_cast<std::size_t>(policy["maximum_regions"].number(kMaximumRegions));
    const auto region_count = add_region_guidance(in, plan, result);

    const auto hint_count = add_hint_guidance(
        in, plan, maximum_probes, max_regions - std::min(max_regions, region_count), result
    );
    add_structure_guidance(
        in, maximum_probes, max_regions - std::min(max_regions, region_count + hint_count), result
    );

    // Radial grids already cover their local shell. The planar receiver pass uses world Z.
    const auto growth_floors = in.exported.gravity_centre
                                   ? std::span<const EnvironmentFloorSample>{}
                                   : std::span<const EnvironmentFloorSample>(result.floors);

    if (result.spatial && !growth_floors.empty()) {
        const bake_detail::Scene geometry(
            in.exported.scene,
            {},
            {.threads = in.execution.threads, .prepare_emission_averages = false}
        );
        result.spatial->surface_receivers = sample_playable_surfaces(
            geometry, water_receivers(in.options.level_directory), growth_floors, in.execution
        );
    }

    // Write the islands, or remove a stale file.
    if (result.spatial) {
        write_islands(options.output_directory, result.floors, result.spatial->field);
    } else {
        fs::remove(options.output_directory / "placement-islands.json");
    }

    clear_outputs(result.sparse, options.resume);

    return result;
}

}  // namespace openrac::lighting
