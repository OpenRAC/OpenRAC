// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reflection configuration, verified GI inputs and walkable room-centre candidates.

#include "enhanced/tools/baker/output/environment_stage.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <sstream>
#include <utility>

#include "common/json.h"
#include "common/profiler.h"
#include "enhanced/lighting/probe_texture_encode.h"
#include "enhanced/tools/baker/output/report.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/floor_matching.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/tools/baker/sources/interior_inputs.h"
#include "enhanced/tools/baker/sources/level_scene.h"

namespace openrac::lighting {
namespace {
void surface_report(
    std::ostream& out, const EnvironmentPlacementReport::SurfaceCoverage& coverage
) {
    out << "{\"version\":3,\"read_only\":true,\"relevant_area\":" << coverage.relevant_area
        << ",\"initial_covered_area\":" << coverage.initial_covered_area
        << ",\"initial_overlap_area\":" << coverage.initial_overlap_area
        << ",\"initial_mean_overlaps\":"
        << coverage.initial_weighted_overlaps / std::max(coverage.relevant_area, 1e-6)
        << ",\"mean_overlaps\":"
        << coverage.weighted_overlaps / std::max(coverage.relevant_area, 1e-6)
        << ",\"initial_mean_captures\":"
        << coverage.initial_distinct_overlaps / std::max(coverage.relevant_area, 1e-6)
        << ",\"mean_captures\":"
        << coverage.distinct_overlaps / std::max(coverage.relevant_area, 1e-6)
        << ",\"covered_area\":" << coverage.covered_area << ",\"weak_area\":" << coverage.weak_area
        << ",\"uncovered_area\":" << coverage.uncovered_area
        << ",\"overlap_area\":" << coverage.overlap_area
        << ",\"added_regions\":" << coverage.added_regions
        << ",\"budget_limited\":" << (coverage.budget_limited ? "true" : "false")
        << ",\"sample_count\":" << coverage.samples.size() << ",\"samples\":[";
    std::vector<unsigned> shown;
    constexpr unsigned kLimit = 50000;

    // Show every poorly covered sample first, up to the limit.
    for (unsigned i = 0; i < coverage.samples.size() && shown.size() < kLimit; ++i) {
        // Under full coverage.
        if (coverage.samples[i].coverage < .999f) {
            shown.push_back(i);
        }
    }

    const auto remaining = kLimit - shown.size();

    const size_t stride = std::max<size_t>(
        1,
        (coverage.samples.size() + std::max<size_t>(1, remaining) - 1)
            / std::max<size_t>(1, remaining)
    );

    // Fill the rest with an even spread of covered samples.
    for (size_t i = 0; i < coverage.samples.size() && shown.size() < kLimit; i += stride) {
        // Covered samples.
        if (coverage.samples[i].coverage >= .999f) {
            shown.push_back(unsigned(i));
        }
    }

    // Write each shown sample.
    for (unsigned i = 0; i < shown.size(); ++i) {
        const auto& c = coverage.samples[shown[i]];

        out << (i ? ",[" : "[") << c.position[0] << ',' << c.position[1] << ',' << c.position[2]
            << ',' << c.normal[0] << ',' << c.normal[1] << ',' << c.normal[2] << ',' << c.area
            << ',' << c.coverage << ',' << c.owner << ',' << c.overlaps << ',' << c.capture_overlaps
            << ']';
    }

    out << "]}";
}

// Bounded file reads are shared by the profile and already-verified GI payloads.
std::vector<std::uint8_t> read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);

    // Inputs are capped at 512 MiB.
    if (!file || file.tellg() < 0 || file.tellg() > std::streamoff(512 * 1024 * 1024)) {
        throw std::runtime_error("cannot read environment bake input");
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.tellg()));

    file.seekg(0);

    // A short read is an error.
    if (!file.read(
            reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        )) {
        throw std::runtime_error("incomplete environment bake input");
    }

    return bytes;
}

// Loads one field only when no completed density field was supplied by the batch controller.
std::vector<ProbeVolume> read_environment_field(const std::filesystem::path& output) {
    const profiling::Zone timing("Read reflection GI field");
    std::vector<ProbeVolume> loaded_volumes;
    std::vector<std::filesystem::path> paths;

    // Retain the former filename order and coarse-first field layout.
    const auto islands_path = output / "placement-islands.json";

    // The islands file lists the local grids when there is one.
    if (std::filesystem::exists(islands_path)) {
        const auto islands = bake_json::document(islands_path);

        // Each listed grid except the sparse one.
        for (const auto& [name, owner] : islands["volumes"].members()) {
            // The sparse grid is not a local grid.
            if (name != "sparse.orpg") {
                paths.push_back(output / name);
            }
        }
    } else {
        // Otherwise every region file in the folder is a local grid.
        for (const auto& entry : std::filesystem::directory_iterator(output)) {
            // Only final local-grid assets participate in reflection lighting.
            if (entry.path().filename().string().starts_with("region-")
                && entry.path().extension() == ".orpg") {
                paths.push_back(entry.path());
            }
        }
    }

    std::sort(paths.begin(), paths.end());
    paths.insert(paths.begin(), output / "sparse.orpg");

    // CPU sampling requires expansion when no density stage supplied decoded maps.
    for (const auto& path : paths) {
        auto volume = decode_probes(read(path));

        loaded_volumes.push_back(std::move(volume));
    }

    return loaded_volumes;
}

// Reads interior-inference.json in `output`, checked to be format 1 with at most 2 million cells.
json::Value read_floor_inference(const std::filesystem::path& output) {
    const auto path = output / "interior-inference.json";

    // Placement needs the floor inference.
    if (!std::filesystem::exists(path)) {
        throw std::runtime_error("environment placement requires interior-inference.json");
    }

    json::Value document;
    std::string error;

    // The inference must be format 1 with at most 2 million cells.
    if (!json::parse_file(path.string(), document, error) || document["format"].number() != 1
        || !document["cells"].is_array() || document["cells"].items().size() > 2'000'000) {
        throw std::runtime_error("invalid environment floor inference: " + error);
    }

    return document;
}

// Returns each region's sorted lighting labels, without repeats, from the floor inference
// `document`.
std::map<unsigned, std::vector<unsigned>> read_region_labels(const json::Value& document) {
    std::map<unsigned, std::vector<unsigned>> labels;

    // Read each region's lighting labels.
    for (const auto& region : document["regions"].items()) {
        const auto id = region["id"].number(-1);

        // A region id is whole, in range, with at most 64 labels.
        if (!region["id"].is_number() || id < 0 || id > 2'000'000 || std::floor(id) != id
            || !region["labels"].is_array() || region["labels"].items().size() > 64) {
            throw std::runtime_error("invalid environment component lighting labels");
        }

        auto& values = labels[unsigned(id)];

        // Read each label.
        for (const auto& label : region["labels"].items()) {
            const auto value = label.number(-1);

            // A label is a whole number in range.
            if (!label.is_number() || value < 0 || value > 2'000'000
                || std::floor(value) != value) {
                throw std::runtime_error("invalid environment lighting label");
            }

            values.push_back(unsigned(value));
        }

        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
    }

    return labels;
}

// Returns the floor cells of the floor inference `document`, each with its region's `labels`.
std::vector<EnvironmentFloorSample> read_floor_cells(
    const json::Value& document, const std::map<unsigned, std::vector<unsigned>>& labels
) {
    std::vector<EnvironmentFloorSample> result;

    // Read each floor cell.
    for (const auto& row : document["cells"].items()) {
        // A cell is five numbers.
        if (!row.is_array() || row.items().size() != 5) {
            throw std::runtime_error("invalid environment floor sample");
        }

        // Each number finite and in range.
        for (unsigned a = 0; a < 5; ++a) {
            // A bad number is a bad file.
            if (!row[a].is_number() || !std::isfinite(row[a].number())
                || std::abs(row[a].number()) > 1e7) {
                throw std::runtime_error("non-finite environment floor sample");
            }
        }

        const auto region = row[3].number();

        // A cell's region is a whole number in range.
        if (region < 0 || region > 2'000'000 || std::floor(region) != region) {
            throw std::runtime_error("invalid environment floor region");
        }

        result.push_back(
            {{float(row[0].number()), float(row[1].number()), float(row[2].number())},
             static_cast<unsigned>(region),
             float(row[4].number()),
             false,
             {}}
        );

        // Give the cell its region's labels.
        if (const auto found = labels.find(unsigned(region)); found != labels.end()) {
            result.back().lighting_labels = found->second;
        }
    }

    return result;
}

// Joins the cells of `result` along the walkable edges of the floor inference `document`.
void read_floor_edges(const json::Value& document, std::vector<EnvironmentFloorSample>& result) {
    // Placement needs the walkable floor graph.
    if (!document["walkable_edges"].is_array()) {
        throw std::runtime_error("environment placement needs a current walkable floor graph");
    }

    // Read each edge.
    for (const auto& edge : document["walkable_edges"].items()) {
        // An edge joins two cells.
        if (!edge.is_array() || edge.items().size() != 2) {
            throw std::runtime_error("invalid environment floor edge");
        }

        // Both ends must be cells.
        for (unsigned a = 0; a < 2; ++a) {
            const auto value = edge[a].number(-1);

            // An end out of range is a bad file.
            if (!edge[a].is_number() || value < 0 || value >= double(result.size())
                || std::floor(value) != value) {
                throw std::runtime_error("invalid environment floor edge index");
            }
        }

        const auto a = static_cast<unsigned>(edge[0].number());
        const auto b = static_cast<unsigned>(edge[1].number());

        result[a].neighbours.push_back(b);
        result[b].neighbours.push_back(a);
    }
}

// Marks the floors of `result` that the gameplay anchors of seed-plan.json in `output` match.
// False when the plan has no anchors and `require_anchors` is false: there is no placement.
bool match_gameplay_anchors(
    const std::filesystem::path& output,
    std::vector<EnvironmentFloorSample>& result,
    bool require_anchors
) {
    json::Value seeds;
    std::string error;

    // Placement needs the gameplay floor anchors.
    if (!json::parse_file((output / "seed-plan.json").string(), seeds, error)) {
        throw std::runtime_error("environment placement needs gameplay floor anchors: " + error);
    }

    // Without anchors, and none required, there is no placement.
    if (!require_anchors && seeds["floor_anchors"].is_null() && seeds["moby_seeds"].is_null()) {
        return false;
    }

    const auto matched = match_floor_evidence(result, seeds);

    // Invalid matching inputs cannot authorize gameplay-reachable floors.
    if (!matched) {
        throw std::runtime_error(matched.error().message);
    }

    // Gameplay anchors are the strongest evidence.
    for (auto& floor : result) {
        // Anchored cells.
        if (floor.anchor) {
            floor.evidence = 1;
            floor.gameplay_anchor = true;
        }
    }

    return true;
}

// Anchors the floors of `result` inside the playable areas of `level`'s profile.
void anchor_playable_areas(
    const std::filesystem::path& level, std::vector<EnvironmentFloorSample>& result
) {
    const auto profile = load_level_bake_profile(level);

    // These boxes authorize existing supported samples only; they never create coverage
    // in empty space or relax slope, body clearance, or physical floor adjacency.
    for (auto& floor : result) {
        // Each area.
        for (const auto& area : profile.playable_areas) {
            bool inside = true;

            // Inside on every axis.
            for (unsigned axis = 0; axis < 3; ++axis) {
                inside = inside && floor.position[axis] >= area.minimum[axis]
                         && floor.position[axis] <= area.maximum[axis];
            }

            // A floor inside an area is anchored.
            if (inside) {
                floor.anchor = true;
                floor.evidence = 2;
                break;
            }
        }
    }
}

// Returns the indices, in order, of the floors of `result` that the floor graph joins to an
// anchored floor; empty when no floor is anchored.
std::vector<unsigned> reached_floors(const std::vector<EnvironmentFloorSample>& result) {
    std::vector<unsigned> pending;
    std::vector<unsigned> remap(result.size(), ~0u);

    // Start from every anchored floor.
    for (unsigned a = 0; a < result.size(); ++a) {
        // Anchored floors.
        if (result[a].anchor) {
            remap[a] = 0;
            pending.push_back(a);
        }
    }

    // Flood the floor graph from the anchors.
    for (unsigned i = 0; i < pending.size(); ++i) {
        // Each neighbour.
        for (auto b : result[pending[i]].neighbours) {
            // Visit each floor once.
            if (remap[b] == ~0u) {
                remap[b] = 0;
                pending.push_back(b);
            }
        }
    }

    std::sort(pending.begin(), pending.end());

    return pending;
}

// Moves the `reached` floors out of `result`, renumbering their neighbours to match.
std::vector<EnvironmentFloorSample> keep_reached(
    std::vector<EnvironmentFloorSample>& result, const std::vector<unsigned>& reached
) {
    std::vector<unsigned> remap(result.size(), ~0u);

    // Number the reached floors in order.
    for (unsigned i = 0; i < reached.size(); ++i) {
        remap[reached[i]] = i;
    }

    std::vector<EnvironmentFloorSample> reachable;

    reachable.reserve(reached.size());

    // Keep only reached floors, renumbering their neighbours.
    for (auto a : reached) {
        auto floor = std::move(result[a]);

        // Renumber each neighbour.
        for (auto& b : floor.neighbours) {
            b = remap[b];
        }

        reachable.push_back(std::move(floor));
    }

    return reachable;
}
}  // namespace

// Reuse collision walkability and connected-room identities from the interior preparation stage.
std::vector<EnvironmentFloorSample> read_environment_floors(
    const std::filesystem::path& output,
    const std::filesystem::path& level,
    const BakeTraversalSettings& traversal,
    bool require_anchors
) {
    const profiling::Zone timing("Read playable floors");

    const auto document = read_floor_inference(output);
    auto result = read_floor_cells(document, read_region_labels(document));

    read_floor_edges(document, result);

    // Without anchors, and none required, there is no placement.
    if (!match_gameplay_anchors(output, result, require_anchors)) {
        return {};
    }

    // The profile's playable areas anchor the floors inside them.
    if (!level.empty()) {
        anchor_playable_areas(level, result);
    }

    // Water entries can establish reachability for otherwise disconnected basin floors.
    // Keep those candidates until the combined land/swimming graph has been checked.
    append_exported_water(output, result, level, traversal);

    // Share only gameplay-reachable space with GI fitting and medial diagnostics. The full
    // inferred collision graph includes disconnected roofs and cavities that are not gameplay.
    const auto reached = reached_floors(result);

    // Without anchors there is nothing to place on.
    if (reached.empty()) {
        // Without anchors, and none required, there is no placement.
        if (!require_anchors) {
            return {};
        }

        throw std::runtime_error("medial planning requires gameplay floor anchors");
    }

    return keep_reached(result, reached);
}

namespace {
// Writes `values` separated by commas.
template <class Values>
void write_values(std::ostream& out, const Values& values) {
    // Write each value.
    for (unsigned i = 0; i < values.size(); ++i) {
        out << (i ? "," : "") << values[i];
    }
}

// Writes each point of `points` as `[x,y,z]`, separated by commas.
template <class Points>
void write_points(std::ostream& out, const Points& points) {
    // Write each point.
    for (unsigned i = 0; i < points.size(); ++i) {
        const auto p = points[i];

        out << (i ? "," : "") << '[' << p[0] << ',' << p[1] << ',' << p[2] << ']';
    }
}

// Returns where the report's reflection captures came from.
const char* placement_source(const EnvironmentPlacementReport& report) {
    // Authored volumes come first, then a global capture, then layered regions.
    if (report.authored_volumes) {
        return "authored_volumes";
    }

    // A global capture.
    if (report.global_capture) {
        return "global_probe";
    }

    // Layered regions, else the older floor watershed.
    if (report.layered_regions) {
        return "layered_watershed";
    }

    return "legacy_floor_watershed";
}

// Writes the report's opening and its counts, up to the opening of its owner list.
void write_placement_counts(
    std::ostream& out, const EnvironmentPlacementReport& report, const std::string& covered_fraction
) {
    out << "{\n  \"version\": 2,\n  \"projection_bounds_are_regions\": true,\n  \"input_floors\": "
        << report.input_floors << ",\n  \"placement_source\": \"" << placement_source(report)
        << "\",\n  \"authored_volumes\": " << report.authored_volumes << ",\n  \"global_capture\": "
        << (report.global_capture ? std::to_string(*report.global_capture) : "null")
        << ",\n  \"playable_floors\": " << report.playable_floors
        << ",\n  \"rejected_floors\": " << report.rejected_floors
        << ",\n  \"unsupported_floors\": " << report.unsupported_floors
        << ",\n  \"receiver_only_floors\": " << report.receiver_only_floors
        << ",\n  \"spaces_before_merge\": " << report.spaces_before_merge
        << ",\n  \"merged_fragments\": " << report.merged_fragments
        << ",\n  \"merged_graph_gaps\": " << report.merged_graph_gaps
        << ",\n  \"merged_floor_components\": " << report.merged_floor_components
        << ",\n  \"bridged_floor_edges\": " << report.bridged_floor_edges
        << ",\n  \"lighting_spaces\": " << report.lighting_spaces
        << ",\n  \"validation_samples\": " << report.validation_samples
        << ",\n  \"unpruned_probes\": " << report.unpruned_probes
        << ",\n  \"pruned_probes\": " << report.pruned_probes
        << ",\n  \"ownership_conflicts\": " << report.ownership_conflicts
        << ",\n  \"covered_fraction\": " << covered_fraction
        << ",\n  \"merge_covered_fraction\": " << report.covered_fraction
        << ",\n  \"locality_conflicts\": " << report.locality_conflicts
        << ",\n  \"merge_pair_attempts\": " << report.merge_pair_attempts
        << ",\n  \"merge_position_trials\": " << report.merge_position_trials
        << ",\n  \"minimum_coverage\": " << report.minimum_coverage << ",\n  \"owners\": [";
}

// Writes the owners, the watershed and the per-floor lists, up to the spacing conflicts.
void write_floor_lists(std::ostream& out, const EnvironmentPlacementReport& report) {
    // Write each owner.
    write_values(out, report.owners);

    out << "],\n  \"watershed\": [";

    // Write each watershed sample.
    for (unsigned i = 0; i < report.watershed.size(); ++i) {
        const auto& [p, basin, clearance, water_surface] = report.watershed[i];
        out << (i ? "," : "") << '[' << p[0] << ',' << p[1] << ',' << p[2] << ',' << basin << ','
            << clearance << ',' << (water_surface ? "true" : "false") << ']';
    }

    out << "],\n  \"floor_locality_radii\": [";

    // Write each floor's locality radius.
    write_values(out, report.floor_locality_radii);

    out << "],\n  \"floor_roofs\": [";

    // Write each floor's roof flag.
    for (unsigned i = 0; i < report.floor_roofs.size(); ++i) {
        out << (i ? "," : "") << (report.floor_roofs[i] ? "true" : "false");
    }

    out << "],\n  \"occlusion_separated_pairs\": " << report.occlusion_separated_pairs
        << ",\n  \"spacing_conflicts\": [";

    // Write each spacing conflict.
    for (unsigned i = 0; i < report.spacing_conflicts.size(); ++i) {
        out << (i ? "," : "") << '[' << report.spacing_conflicts[i][0] << ','
            << report.spacing_conflicts[i][1] << ']';
    }
}

// Writes the capture positions, bounds, influences, projections and submerged captures.
void write_capture_lists(std::ostream& out, const EnvironmentPlacementReport& report) {
    out << "],\n  \"capture_positions\": [";

    // Write each capture position.
    write_points(out, report.capture_positions);

    out << "],\n  \"capture_bounds\": [";

    // Write each capture's bounds.
    for (unsigned i = 0; i < report.capture_bounds.size(); ++i) {
        const auto& probe = report.capture_bounds[i];

        out << (i ? "," : "") << '[' << probe.minimum[0] << ',' << probe.minimum[1] << ','
            << probe.minimum[2] << ',' << probe.maximum[0] << ',' << probe.maximum[1] << ','
            << probe.maximum[2] << ',' << probe.frame.axis[0] << ',' << probe.frame.axis[1] << ','
            << probe.frame.pitch[0] << ',' << probe.frame.pitch[1] << ',' << probe.frame.roll[0]
            << ',' << probe.frame.roll[1] << ']';
    }

    out << "],\n  \"influence_captures\": [";

    // Write each influence's capture.
    write_values(out, report.influence_captures);

    out << "],\n  \"influence_owners\": [";

    // Write each influence's owner.
    write_values(out, report.influence_owners);

    out << "],\n  \"projection_bounds\": [";

    // Write each capture's projection bounds.
    for (unsigned i = 0; i < report.capture_projections.size(); ++i) {
        const auto& p = report.capture_projections[i];

        out << (i ? "," : "") << '[' << p.projection_minimum[0] << ',' << p.projection_minimum[1]
            << ',' << p.projection_minimum[2] << ',' << p.projection_maximum[0] << ','
            << p.projection_maximum[1] << ',' << p.projection_maximum[2] << ',' << p.frame.axis[0]
            << ',' << p.frame.axis[1] << ',' << p.frame.pitch[0] << ',' << p.frame.pitch[1] << ','
            << p.frame.roll[0] << ',' << p.frame.roll[1] << ']';
    }

    out << "],\n  \"submerged_captures\": [";

    // Write each submerged capture.
    write_values(out, report.submerged_captures);
}

// Writes the capture moves and the lighting spaces.
void write_space_lists(std::ostream& out, const EnvironmentPlacementReport& report) {
    out << "],\n  \"capture_moves\": [";

    // Write each capture move.
    for (unsigned i = 0; i < report.capture_moves.size(); ++i) {
        const auto& move = report.capture_moves[i];

        out << (i ? "," : "") << "{\"from\":[" << move.from[0] << ',' << move.from[1] << ','
            << move.from[2] << "],\"to\":[" << move.to[0] << ',' << move.to[1] << ',' << move.to[2]
            << "]}";
    }

    out << "],\n  \"spaces\": [";

    // Write each space.
    for (unsigned i = 0; i < report.spaces.size(); ++i) {
        const auto& space = report.spaces[i];

        out << (i ? "," : "") << "{\"cells\":" << space.cells
            << ",\"authored_region\":" << space.authored_region
            << ",\"sky_band\":" << space.sky_band;
        auto point = [&](const char* name, Float3 p) {
            out << ",\"" << name << "\":[" << p[0] << ',' << p[1] << ',' << p[2] << ']';
        };
        point("minimum", space.minimum);
        point("maximum", space.maximum);
        point("light", space.light);
        out << ",\"underwater\":" << (space.underwater ? "true" : "false") << ",\"water_height\":";

        // A dry space has no water height.
        if (space.water_height) {
            out << *space.water_height;
        } else {
            out << "null";
        }

        out << ",\"neighbours\":[";

        // Write the space's neighbours.
        for (unsigned n = 0; n < space.neighbours.size(); ++n) {
            out << (n ? "," : "") << space.neighbours[n];
        }

        out << "]}";
    }
}

// Writes the placement conflicts and the uncovered and unsupported points.
void write_miss_lists(std::ostream& out, const EnvironmentPlacementReport& report) {
    out << "],\n  \"placement_conflicts\": [";

    // Write each placement conflict.
    for (unsigned i = 0; i < report.placement_conflicts.size(); ++i) {
        const auto& c = report.placement_conflicts[i];

        out << (i ? ",[" : "[") << c.position[0] << ',' << c.position[1] << ',' << c.position[2]
            << ',' << c.capture << ',' << c.source_floor << ',' << c.receiver_floor << ','
            << c.origin[0] << ',' << c.origin[1] << ',' << c.origin[2] << ',';

        // An infinite distance is written as null.
        if (std::isfinite(c.distance)) {
            out << c.distance;
        } else {
            out << "null";
        }

        out << ',' << c.limit << ',' << (c.ownership ? 1 : 0) << ']';
    }

    out << "],\n  \"uncovered\": [";

    // Write each uncovered point.
    write_points(out, report.uncovered);

    out << "],\n  \"uncovered_owners\": [";

    // Write each uncovered point's owner.
    write_values(out, report.uncovered_owners);

    out << "],\n  \"unsupported\": [";

    // Write each unsupported point.
    write_points(out, report.unsupported);
}

// Writes the probe merges, the tolerated misses, the coverage hash and the receivers.
void write_receiver_lists(std::ostream& out, const EnvironmentPlacementReport& report) {
    out << "],\n  \"probe_merges\": [";

    // Write each merge.
    for (unsigned i = 0; i < report.probe_merges.size(); ++i) {
        const auto& merge = report.probe_merges[i];

        out << (i ? "," : "") << "{\"overlap\":" << merge.overlap
            << ",\"loss_fraction\":" << merge.loss_fraction << ",\"trials\":" << merge.trials;
        auto point = [&](const char* name, Float3 p) {
            out << ",\"" << name << "\":[" << p[0] << ',' << p[1] << ',' << p[2] << ']';
        };
        point("a", merge.a);
        point("b", merge.b);
        point("replacement", merge.replacement);
        out << '}';
    }

    out << "],\n  \"tolerated_misses\": [";

    // Write each tolerated miss.
    write_points(out, report.tolerated_misses);

    out << "],\n  \"coverage_hash\": \"" << report.coverage_hash
        << "\",\n  \"receiver_coverage\": [";

    // Write each receiver's coverage.
    for (unsigned i = 0; i < report.receivers.size(); ++i) {
        const auto& receiver = report.receivers[i];

        out << (i ? "," : "") << '[' << receiver.position[0] << ',' << receiver.position[1] << ','
            << receiver.position[2] << ',' << receiver.height << ",[";

        // Write the receiver's probes.
        for (unsigned p = 0; p < receiver.probes.size(); ++p) {
            out << (p ? "," : "") << receiver.probes[p];
        }

        out << "]," << (receiver.water_surface ? "true" : "false") << ']';
    }
}

// Written on success and failure so safety limits and rejected floors remain inspectable.
void placement_report(
    const std::filesystem::path& output, const EnvironmentPlacementReport& report
) {
    const auto samples = report.validation_samples;

    const auto covered_fraction =
        samples ? std::to_string(1.0 - static_cast<double>(report.uncovered.size()) / samples)
                : "null";
    std::ofstream out(output / "environment-placement-report.json");

    write_placement_counts(out, report, covered_fraction);
    write_floor_lists(out, report);
    write_capture_lists(out, report);
    write_space_lists(out, report);
    write_miss_lists(out, report);
    write_receiver_lists(out, report);
    out << "],\"surface_coverage\":";
    surface_report(out, report.surface_coverage);
    out << "}\n";

    // A failed write is an error.
    if (!out) {
        throw std::runtime_error("cannot write environment placement diagnostics");
    }
}

// Returns the support triangles of `level`'s collision as a scene for visibility tests.
BakeScene support_collision(const std::filesystem::path& level) {
    const auto triangles = load_coverage_collision(level);

    // Loading the collision must succeed.
    if (!triangles) {
        throw std::runtime_error(triangles.error().message);
    }

    BakeScene collision;

    // Visibility uses only support triangles.
    for (const auto& triangle : *triangles) {
        // Copy each support triangle.
        if (triangle.support) {
            BakeTriangle solid;

            solid.vertices = triangle.vertices;
            collision.triangles.push_back(solid);
        }
    }

    return collision;
}

// Returns the text of the `previous` placement report with its surface coverage replaced by
// `surface`.
std::string replace_surface_coverage(
    const json::Value& previous, const EnvironmentPlacementReport::SurfaceCoverage& surface
) {
    std::ostringstream report;

    report << std::setprecision(9) << '{';
    bool comma = false;

    // Copy the old report, replacing its surface coverage.
    for (const auto& [name, value] : previous.members()) {
        report << (comma ? "," : "") << '"' << name << "\":";
        comma = true;

        // The surface coverage is written again.
        if (name == "surface_coverage") {
            surface_report(report, surface);
        } else {
            report << bake_json::json_text(value);
        }
    }

    // Add the surface coverage when the old report had none.
    if (!previous["surface_coverage"].is_object()) {
        report << ",\"surface_coverage\":";
        surface_report(report, surface);
    }

    report << "}\n";

    return report.str();
}

// What one reflection bake reads, shared by its steps.
struct EnvironmentBake {
    const EnvironmentStageInput& input;     // The level, output and transport inputs.
    const EnvironmentBakeSettings& config;  // The level's reflection settings.
    std::span<const ProbeVolume> volumes;   // The verified GI field.
    const BakeExecution& execution;         // Worker threads.
    std::ostream& log;                      // Progress lines.
};

// Returns the verified GI field the reflections sample: the input's, or the one in the output
// folder read into `loaded_volumes`; each grid is checked against the sparse one.
std::span<const ProbeVolume> environment_field(
    const EnvironmentStageInput& input, std::vector<ProbeVolume>& loaded_volumes
) {
    auto volumes = input.verified_field;

    // Standalone or density-disabled bakes still load their complete verified GI field.
    if (volumes.empty()) {
        loaded_volumes = read_environment_field(input.output);
        volumes = loaded_volumes;
    }

    // Reused fields retain the same identity and containment checks as freshly loaded inputs.
    for (std::size_t index = 1; index < volumes.size(); ++index) {
        validate_probe_pair(volumes[0], volumes[index]);
    }

    return volumes;
}

// Places and photographs the reflection captures into `asset`, filling `placement`; writes the
// placement report when it fails. False when the level has no playable floors to place on.
bool bake_captures(
    const EnvironmentBake& bake, EnvironmentPlacementReport& placement, EnvironmentAsset& asset
) {
    const auto& input = bake.input;
    const auto& config = bake.config;

    // Any failure is reported for the level.
    try {
        std::vector<EnvironmentFloorSample> loaded_floors;
        auto floors = input.floors;

        // Normal batches reuse the immutable GI floor graph; standalone callers still load their own.
        if (config.uses_floor_placement() && floors.empty()) {
            // Without floors, a level that does not need full coverage goes without captures.
            if (!config.require_full_coverage
                && !std::filesystem::is_regular_file(input.output / "interior-inference.json")) {
                bake.log << "No playable floors available for reflection probes\n";
                return false;
            }

            loaded_floors = read_environment_floors(
                input.output, input.level, input.settings.traversal, config.require_full_coverage
            );
            floors = loaded_floors;
        }

        std::optional<BakeScene> collision;

        // Floor placement uses the collision when the level has it.
        if (config.uses_floor_placement()
            && std::filesystem::exists(input.level / "collision.glb")) {
            collision = support_collision(input.level);
        }

        asset = bake_environment(
            input.scene,
            input.settings,
            bake.volumes,
            floors,
            config,
            bake.execution,
            &placement,
            collision ? &*collision : nullptr,
            input.spatial
        );
    } catch (...) {
        placement_report(input.output, placement);
        throw;
    }

    return true;
}

// Writes the placement and capture counts of a finished reflection bake to `log`.
void log_placement(
    std::ostream& log, const EnvironmentPlacementReport& placement, const EnvironmentAsset& asset
) {
    log << "Environment spaces: " << placement.spaces_before_merge << " -> "
        << placement.lighting_spaces << " (" << placement.merged_graph_gaps
        << " short graph gaps merged)\n";
    log << "Reflection coverage regions: " << placement.unpruned_probes << " -> "
        << asset.influences.size() << " (" << placement.pruned_probes
        << " redundant regions removed)\n";
    log << "Reflection photographs: " << asset.probes.size() << " serving "
        << asset.influences.size() << " influence regions\n";
    log << "Environment capture merges: " << placement.probe_merges.size() << " replacements, "
        << placement.merge_position_trials << " positions tested; merge coverage "
        << placement.covered_fraction << "\n";
    log << "Environment coverage: " << placement.playable_floors << " playable floors, "
        << placement.lighting_spaces << " lighting spaces, " << placement.validation_samples
        << " receiver samples, " << placement.uncovered.size() << " uncovered, "
        << placement.tolerated_misses.size() << " tolerated floor misses, "
        << placement.receiver_only_floors << " receiver-only floors, "
        << placement.unsupported_floors << " samples without playable render-floor support\n";
    const auto& surface = placement.surface_coverage;

    log << "Reflection surfaces: " << surface.covered_area << "/" << surface.relevant_area
        << " area strongly covered, " << surface.weak_area << " weak, " << surface.uncovered_area
        << " uncovered; " << surface.added_regions << " added regions (read-only audit)\n";
}

// Encodes `asset` into environment.orpe in `output`, checks the saved file and returns its bytes.
std::vector<std::uint8_t> write_environment_asset(
    const std::filesystem::path& output,
    EnvironmentAsset& asset,
    const BakeSettings& settings,
    const BakeExecution& execution
) {
    asset.gi_hash = environment_gi_hash(output);
    const auto bytes = encode_baked_environment(asset, settings.texture_format, execution);
    const auto path = output / "environment.orpe";

    write_bake_file(path, bytes);

    const auto checksum = bake_json::verify_file_checksum(path, bytes);

    // A failed saved-file check cannot publish a reflection capture or its reports.
    if (!checksum) {
        throw std::runtime_error(checksum.error().message);
    }

    // Validate the existing encoded payload without serializing another complete copy.
    decode_gpu_environment(bytes);

    return bytes;
}

// Writes environment-report.json in `output`: each capture of `asset` and the asset's `size` in
// bytes.
void write_environment_report(
    const std::filesystem::path& output, const EnvironmentAsset& asset, std::size_t size
) {
    std::ofstream report(output / "environment-report.json");

    report << "{\n  \"version\": 1,\n  \"resolution\": " << asset.resolution
           << ",\n  \"bytes\": " << size << ",\n  \"probes\": [\n";

    // Write each capture.
    for (std::size_t i = 0; i < asset.probes.size(); ++i) {
        const auto& p = asset.probes[i];

        report << (i ? ",\n" : "") << "    {\"position\": [" << p.position[0] << ","
               << p.position[1] << "," << p.position[2] << "], \"minimum\": [" << p.minimum[0]
               << "," << p.minimum[1] << "," << p.minimum[2] << "], \"maximum\": [" << p.maximum[0]
               << "," << p.maximum[1] << "," << p.maximum[2] << "], \"projection_minimum\": ["
               << p.projection_minimum[0] << ',' << p.projection_minimum[1] << ','
               << p.projection_minimum[2] << "], \"projection_maximum\": ["
               << p.projection_maximum[0] << ',' << p.projection_maximum[1] << ','
               << p.projection_maximum[2] << "], \"orientation\": [" << p.frame.axis[0] << ","
               << p.frame.axis[1] << "], \"pitch\": [" << p.frame.pitch[0] << ','
               << p.frame.pitch[1] << "], \"roll\": [" << p.frame.roll[0] << ',' << p.frame.roll[1]
               << "]}";
    }

    report << "\n  ]\n}\n";

    // A failed write is an error.
    if (!report) {
        throw std::runtime_error("cannot write environment placement report");
    }
}
}  // namespace

void refresh_level_environment_coverage(
    const std::filesystem::path& level, const std::filesystem::path& output
) {
    const auto previous = bake_json::document(output / "environment-placement-report.json");
    const auto& placement = previous["placement_source"].string();

    // Authored influences do not depend on the playable-floor graph.
    if (placement == "global_probe" || placement == "authored_volumes") {
        return;  // Authored influences do not depend on the playable-floor graph.
    }

    const auto settings = load_level_bake_profile(level).activation.bake;
    const auto floors = read_environment_floors(output, level, settings.traversal);
    const auto collision = support_collision(level);
    auto asset = decode_gpu_environment(read(output / "environment.orpe"));

    // The refresh needs the bake's influence regions.
    if (asset.influences.empty()) {
        throw std::runtime_error("coverage refresh requires explicit reflection influence regions");
    }

    scene::LevelData render_level;
    std::string error;

    // The refresh needs the level.
    if (!scene::load_level(level, render_level, error)) {
        throw std::runtime_error(error);
    }

    const auto activation = load_level_bake_profile(level).activation;

    const auto rendered =
        export_probe_scene(render_level, activation.light_set, activation.environment);
    const auto surface = measure_environment_surface_coverage(
        rendered.scene, collision, floors, settings, asset.influences, asset.probes
    );
    const auto text = replace_surface_coverage(previous, surface);
    const auto saved = write_stage_file(output / "environment-placement-report.json", text);

    // A failed write is an error.
    if (!saved) {
        throw std::runtime_error(saved.error().message);
    }
}

bool bake_level_environment(
    const EnvironmentStageInput& input, const BakeExecution& execution, std::ostream& log
) {
    const auto& level = input.level;
    const auto& output = input.output;
    const auto& settings = input.settings;
    const profiling::Zone timing("Prepare and bake reflections");

    const auto config = load_level_bake_profile(level, input.overrides).environment;

    // A level without reflections does nothing.
    if (!config.enabled) {
        return false;
    }

    const auto start = std::chrono::steady_clock::now();
    std::vector<ProbeVolume> loaded_volumes;
    const auto volumes = environment_field(input, loaded_volumes);

    log << "Baking environment probes after GI\n" << std::flush;
    EnvironmentPlacementReport placement;
    EnvironmentAsset asset;

    // A level without playable floors goes without captures.
    if (!bake_captures({input, config, volumes, execution, log}, placement, asset)) {
        return true;
    }

    log_placement(log, placement, asset);

    // Without safe captures the level uses local GI.
    if (asset.probes.empty()) {
        placement_report(output, placement);
        log << "No safe reflection captures; using local GI\n";
        return true;
    }

    const auto bytes = write_environment_asset(output, asset, settings, execution);

    placement.coverage_hash =
        environment_capture_hash(asset.probes, asset.gi_hash, asset.influences);
    placement_report(output, placement);
    write_environment_report(output, asset, bytes.size());
    log << "Verified environment probes " << asset.probes.size() << ", " << bytes.size()
        << " bytes, "
        << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()
        << " seconds\n"
        << std::flush;

    return false;
}
}  // namespace openrac::lighting
