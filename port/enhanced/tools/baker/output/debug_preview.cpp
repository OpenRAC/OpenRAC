// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the HTML debug preview of a bake (debug_preview.h): the level mesh and the baked grids.

#include "enhanced/tools/baker/output/debug_preview.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "debug_preview_html.h"
#include "enhanced/lighting/probes.h"
#include "enhanced/tools/baker/output/environment_stage.h"
#include "enhanced/tools/baker/output/gi_hint_report.h"
#include "enhanced/tools/baker/output/report_storage.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/structure_hints.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/tools/baker/sources/interior_inputs.h"
#include "enhanced/tools/baker/sources/level_scene.h"
#include "enhanced/tools/baker/sources/scene_geometry.h"

namespace openrac::lighting {
namespace {
// Returns the published grid files of `bake`: those its registry lists, or every region file when
// there is no registry, sorted, with the sparse grid first. Throws on a bad listed name.
std::vector<std::filesystem::path> gi_paths(const std::filesystem::path& bake) {
    std::vector<std::filesystem::path> paths;
    const auto registry = bake / "sparse.orpg.regions.json";

    // The registry lists the published grids when there is one.
    if (std::filesystem::exists(registry)) {
        const auto document = bake_json::document(registry);

        // Each listed grid.
        for (const auto& entry : document["regions"].items()) {
            const auto& name = entry.string();
            const auto path = std::filesystem::path(name);

            // Only plain region file names are read; others are bad.
            if (name.starts_with("region-") && path.extension() == ".orpg"
                && path == path.filename()) {
                paths.push_back(bake / path);
            } else {
                throw std::runtime_error("invalid GI preview region filename");
            }
        }
    } else {
        // Otherwise every region file in the folder.
        for (const auto& entry : std::filesystem::directory_iterator(bake)) {
            // Region files only.
            if (entry.path().filename().string().starts_with("region-")
                && entry.path().extension() == ".orpg") {
                paths.push_back(entry.path());
            }
        }
    }

    std::sort(paths.begin(), paths.end());

    // The sparse grid comes first.
    if (std::filesystem::exists(bake / "sparse.orpg")) {
        paths.insert(paths.begin(), bake / "sparse.orpg");
    }

    return paths;
}

// Writes the grid's file name as a JSON string; throws on a name that could break the page.
void write_gi_name(std::ostream& out, const std::filesystem::path& path) {
    out << "\"name\":\"";

    // Keep file names safe inside the inline JSON script.
    for (const auto c : path.filename().string()) {
        // A name that could break the page is refused.
        if (c == '<' || c == '"' || c == '\\' || static_cast<unsigned char>(c) < 32) {
            throw std::runtime_error("invalid GI preview filename");
        }

        out.put(c);
    }

    out << '"';
}

// Writes the grid's islands from its `ownership` entry: the list, and the single island or null.
void write_gi_islands(std::ostream& out, const json::Value& ownership) {
    out << ",\"islands\":";

    // The islands it covers: a list or one number.
    if (ownership.is_array()) {
        out << bake_json::json_text(ownership);
    } else if (ownership.is_number()) {
        out << '[' << ownership.number() << ']';
    } else {
        out << "[]";
    }

    out << ",\"island\":";

    // A single island, when there is exactly one.
    if (ownership.is_array() && ownership.items().size() == 1) {
        out << ownership[0].number();
    } else if (ownership.is_number()) {
        out << ownership.number();
    } else {
        out << "null";
    }
}

// Returns the page's state of `probe`: 0 invalid, 2 relocated, 1 in place.
int probe_state(const Probe& probe) {
    // An invalid probe.
    if (!probe.valid) {
        return 0;
    }

    // A relocated probe.
    if (probe.relocated) {
        return 2;
    }

    return 1;
}

// Writes the frame of `grid` and the position and state of every probe of `volume`.
void write_gi_probes(std::ostream& out, const ProbeVolume& volume) {
    const auto& grid = volume.grid;

    const auto triple = [&](const char* name, const auto& values) {
        out << ",\"" << name << "\":[" << values[0] << ',' << values[1] << ',' << values[2] << ']';
    };
    triple("origin", grid.origin);
    triple("spacing", grid.spacing);
    triple("dimensions", grid.dimensions);
    out << ",\"axis\":[" << grid.frame.axis[0] << ',' << grid.frame.axis[1] << ']';
    out << ",\"pitch\":[" << grid.frame.pitch[0] << ',' << grid.frame.pitch[1] << ']';
    out << ",\"roll\":[" << grid.frame.roll[0] << ',' << grid.frame.roll[1] << ']';
    out << ",\"probes\":[";

    // Write each probe.
    for (std::size_t i = 0; i < volume.probes.size(); ++i) {
        const auto p = volume.position(i);

        out << (i ? ",[" : "[") << p[0] << ',' << p[1] << ',' << p[2] << ','
            << probe_state(volume.probes[i]) << ']';
    }

    out << "]}";
}

// Read the published grids, including their actual relocation and validity metadata.
void write_gi(std::ostream& out, const std::filesystem::path& bake) {
    const auto island_path = bake / "placement-islands.json";

    const auto islands =
        std::filesystem::exists(island_path) ? bake_json::document(island_path) : json::Value{};
    const auto paths = gi_paths(bake);

    out << '[';
    bool comma = false;

    // Write each grid.
    for (const auto& path : paths) {
        const auto volume = decode_gpu_probes(bake_json::source_bytes(path));

        out << (comma ? ",{" : "{");
        write_gi_name(out, path);
        write_gi_islands(out, islands["volumes"][path.filename().string()]);
        write_gi_probes(out, volume);
        comma = true;
    }

    out << ']';
}

// Writes one corner as base64 of its little-endian float32 XYZ bytes.
void write_base64_vertex(std::ostream& out, const Float3& vertex) {
    constexpr std::string_view kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::array<unsigned, 12> bytes{};

    // Little-endian bytes per axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const auto bits = std::bit_cast<std::uint32_t>(vertex[axis]);

        // Each byte.
        for (unsigned byte = 0; byte < 4; ++byte) {
            bytes[4 * axis + byte] = (bits >> (8 * byte)) & 255;
        }
    }

    // Base64, three bytes at a time.
    for (unsigned i = 0; i < bytes.size(); i += 3) {
        const auto bits = bytes[i] << 16 | bytes[i + 1] << 8 | bytes[i + 2];

        // Four characters.
        for (const unsigned shift : {18u, 12u, 6u, 0u}) {
            out.put(kAlphabet[(bits >> shift) & 63]);
        }
    }
}

// The viewer reads packed little-endian float32 XYZ triples.
std::vector<unsigned> write_mesh(std::ostream& out, const std::filesystem::path& level) {
    // Without collision there is no mesh.
    if (!std::filesystem::exists(level / "collision.glb")) {
        return {};
    }

    const auto mesh = load_coverage_collision(level);

    // The collision must load.
    if (!mesh) {
        throw std::runtime_error(mesh.error().message);
    }

    std::vector<unsigned> water_triangles;

    // Write every triangle, noting the water ones.
    for (unsigned index = 0; index < mesh->size(); ++index) {
        const auto& triangle = (*mesh)[index];

        // Non-support triangles are water.
        if (!triangle.support) {
            water_triangles.push_back(index);
        }

        // Each corner, as base64 of its float bytes.
        for (const auto& vertex : triangle.vertices) {
            write_base64_vertex(out, vertex);
        }
    }

    return water_triangles;
}

// Writes the uncovered floor receivers of `report` with their probes, then whether each is water.
void write_uncovered_receivers(std::ostream& page, const json::Value& report) {
    // These report fields contain numeric arrays only.
    page << "{\"points\":[";
    bool comma = false;

    // Write the uncovered floor receivers.
    for (const auto& receiver : report["receiver_coverage"].items()) {
        // Only uncovered receivers with probes.
        if (receiver.items().size() < 5 || receiver[3].number(-1) != 0) {
            continue;
        }

        page << (comma ? ",[" : "[") << receiver[0].number() << ',' << receiver[1].number() << ','
             << receiver[2].number();

        // Their probes.
        for (const auto& probe : receiver[4].items()) {
            page << ',' << probe.number();
        }

        page << ']';
        comma = true;
    }

    page << ']';
    page << ",\"water\":[";
    comma = false;

    // Write the receivers again for the second list.
    for (const auto& receiver : report["receiver_coverage"].items()) {
        // Only uncovered receivers with probes.
        if (receiver.items().size() < 5 || receiver[3].number(-1) != 0) {
            continue;
        }

        page << (comma ? "," : "") << (receiver[5].boolean() ? "true" : "false");
        comma = true;
    }

    page << ']';
}

// Returns the global capture of `report` as JSON: its number, 0 for a global probe, or null.
std::string global_capture(const json::Value& report) {
    // A numbered capture.
    if (report["global_capture"].is_number()) {
        return bake_json::json_text(report["global_capture"]);
    }

    // A global probe is capture 0.
    if (report["placement_source"].string() == "global_probe") {
        return "0";
    }

    return "null";
}

// Writes the reflection placement fields of `report`, with every `<` of its lists escaped.
void write_reflection_placement(std::ostream& page, const json::Value& report) {
    page << ",\"projection_bounds_are_regions\":"
         << (report["projection_bounds_are_regions"].boolean() ? "true" : "false");
    page << ",\"global_capture\":" << global_capture(report);
    page << ",\"authored_reflection_count\":" << report["authored_volumes"].number();

    // Copy the placement report's lists into the page.
    for (const auto& [key, source] :
         {std::pair{"captures", "capture_positions"},
          std::pair{"owners", "owners"},
          std::pair{"boxes", "capture_bounds"},
          std::pair{"influence_captures", "influence_captures"},
          std::pair{"influence_owners", "influence_owners"},
          std::pair{"projection_bounds", "projection_bounds"},
          std::pair{"spaces", "spaces"},
          std::pair{"watershed", "watershed"}}) {
        page << ",\"" << key << "\":";
        auto encoded = report[source].is_array() ? bake_json::json_text(report[source]) : "[]";

        // Escape < so the JSON cannot end the script.
        for (const char c : encoded) {
            // Escape each <.
            if (c == '<') {
                page << "\\u003c";
            } else {
                page.put(c);
            }
        }
    }
}

// Writes whether the placement `failed` and the failure lists and counts of `report`.
void write_placement_failures(std::ostream& page, const json::Value& report, bool failed) {
    page << ",\"placement_failures\":{\"failed\":" << (failed ? "true" : "false");

    // Copy the failure lists.
    for (const auto* name : {"uncovered", "uncovered_owners", "placement_conflicts"}) {
        page << ",\"" << name
             << "\":" << (report[name].is_array() ? bake_json::json_text(report[name]) : "[]");
    }

    page << ",\"locality_conflicts\":" << report["locality_conflicts"].number()
         << ",\"ownership_conflicts\":" << report["ownership_conflicts"].number() << '}';
}

// Returns which of `floors` the gameplay anchors reach through the floor graph.
std::vector<bool> gameplay_reached_floors(std::span<const EnvironmentFloorSample> floors) {
    std::vector<bool> gameplay_reached(floors.size());
    std::vector<unsigned> pending;

    // Start from the gameplay anchors.
    for (unsigned i = 0; i < floors.size(); ++i) {
        // Anchored floors.
        if (floors[i].gameplay_anchor) {
            gameplay_reached[i] = true;
            pending.push_back(i);
        }
    }

    // Flood the floor graph from the anchors.
    for (unsigned i = 0; i < pending.size(); ++i) {
        // Each neighbour.
        for (auto next : floors[pending[i]].neighbours) {
            // Visit each floor once.
            if (!gameplay_reached[next]) {
                gameplay_reached[next] = true;
                pending.push_back(next);
            }
        }
    }

    return gameplay_reached;
}

// Writes each floor with evidence, with its island from `islands` and whether gameplay reaches it.
void write_floor_evidence(
    std::ostream& page,
    const std::filesystem::path& level,
    const std::filesystem::path& bake,
    const json::Value& islands
) {
    const auto profile = load_level_bake_profile(level);

    const auto floors =
        read_environment_floors(bake, level, profile.activation.bake.traversal, false);
    const auto gameplay_reached = gameplay_reached_floors(floors);
    bool comma = false;

    // Write each floor with evidence.
    for (unsigned i = 0; i < floors.size(); ++i) {
        const auto& floor = floors[i];

        // Floors without evidence are left out.
        if (!floor.evidence) {
            continue;
        }

        page << (comma ? ",[" : "[") << floor.position[0] << ',' << floor.position[1] << ','
             << floor.position[2] << ',' << floor.evidence << ','
             << islands["samples"][i][3].number(-1) << ','
             << (gameplay_reached[i] ? "true" : "false") << ']';
        comma = true;
    }
}

// Writes the level profile's playable areas.
void write_playable_areas(std::ostream& page, const std::filesystem::path& level) {
    page << "],\"playable_areas\":[";
    bool comma = false;

    // Write each playable area.
    for (const auto& area : load_level_bake_profile(level).playable_areas) {
        page << (comma ? ",[" : "[") << area.minimum[0] << ',' << area.minimum[1] << ','
             << area.minimum[2] << ',' << area.maximum[0] << ',' << area.maximum[1] << ','
             << area.maximum[2] << ']';
        comma = true;
    }

    page << ']';
}

// Writes the medial axis segments, markers and entrances of the bake's `medial-axis.json`.
void write_medial(std::ostream& page, const std::filesystem::path& bake) {
    const auto medial_path = bake / "medial-axis.json";

    const auto medial =
        std::filesystem::exists(medial_path) ? bake_json::document(medial_path) : json::Value{};
    page << ",\"medial\":{\"segments\":"
         << (medial["segments"].is_array() ? bake_json::json_text(medial["segments"]) : "[]")
         << ",\"markers\":"
         << (medial["markers"].is_array() ? bake_json::json_text(medial["markers"]) : "[]")
         << ",\"entrances\":"
         << (medial["entrances"].is_array() ? bake_json::json_text(medial["entrances"]) : "[]")
         << '}';
}

// Writes `fields` as the page field `name`, with every `<` escaped.
void embed_profile_data(
    std::ostream& page, std::string_view name, const bake_json::Object& fields
) {
    auto json = bake_json::json_text(bake_json::object_value(fields));

    // Keep free text from terminating the embedded script.
    for (std::size_t pos = 0; (pos = json.find('<', pos)) != std::string::npos; pos += 6) {
        json.replace(pos, 1, "\\u003c");
    }

    page << ",\"" << name << "\":" << json;
}

// Writes the level's bake profile and structure hints, the structure placement when it matches
// the hints, the profile's target level and the GI hint report.
void write_profiles(
    std::ostream& page, const std::filesystem::path& level, const std::filesystem::path& bake
) {
    embed_profile_data(page, "bake_profile", bake_json::optional_object(level / "probe-bake.json"));
    embed_profile_data(
        page, "structure_hints", bake_json::optional_object(level / "structure-hints.json")
    );
    const auto structure = bake_json::optional_object(bake / "structure-placement.json");

    // Structure hints are shown when the plan matches the current hint file.
    if (const auto hash = structure.find("source_sha256");
        hash != structure.end() && std::filesystem::is_regular_file(level / "structure-hints.json")
        && hash->second.string() == bake_json::file_hash(level / "structure-hints.json")) {
        embed_profile_data(page, "structure_placement", structure);
    }

    const auto manifest = bake_json::optional_object(level / "manifest.json");

    // The profile is embedded when the manifest names the level.
    if (manifest.contains("game") && manifest.contains("version") && manifest.contains("level")) {
        embed_profile_data(
            page,
            "bake_profile_target",
            {{"game", manifest.at("game")},
             {"version", manifest.at("version")},
             {"level", manifest.at("level")}}
        );
    }

    page << ",\"gi_hint_report\":"
         << bake_json::json_text(
                bake_json::object_value(bake_json::optional_object(bake / kGiHintReportName))
            );
}

// Writes the level mesh and the index of each water triangle.
void write_level_mesh(std::ostream& page, const std::filesystem::path& level) {
    page << ",\"mesh\":\"";
    const auto water_triangles = write_mesh(page, level);

    page << "\",\"water_triangles\":[";

    // Write each water triangle's index.
    for (unsigned i = 0; i < water_triangles.size(); ++i) {
        page << (i ? "," : "") << water_triangles[i];
    }
    page << ']';
}

// Include the static transport geometry on request, with the same primitive ranges used by the baker.
void write_render_mesh(std::ostream& page, const std::filesystem::path& level) {
    const auto scene = load_bake_scene_level(level);
    BakeSceneExport transport;
    transport.bounds_min.fill(std::numeric_limits<float>::max());
    transport.bounds_max.fill(std::numeric_limits<float>::lowest());
    std::vector<RenderPrimitiveRange> primitives;
    append_probe_geometry(scene, transport, nullptr, &primitives);
    page << ",\"render_mesh\":\"";
    for (const auto& triangle : transport.scene.triangles) {
        for (const auto& p : triangle.vertices) {
            write_base64_vertex(page, p);
        }
    }
    page << "\",\"render_primitive_ends\":[";
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        page << (i ? "," : "") << primitives[i].end;
    }
    page << "],\"render_object_ranges\":[";
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        page << (i ? "," : "") << '[' << primitives[i].object_first << ','
             << primitives[i].object_end << ']';
    }
    page << "],\"render_components\":[";
    const auto components = render_surface_components(transport.scene);
    for (std::size_t i = 0; i < components.size(); ++i) {
        page << (i ? "," : "") << components[i];
    }
    page << ']';
}

// Writes the page's bake data object from the placement `report`, whether placement `failed`, and
// the bake's grids, islands, floors, medial axis, profiles and mesh.
void write_bake_data(
    std::ostream& page,
    const std::filesystem::path& level,
    const std::filesystem::path& bake,
    const json::Value& report,
    bool failed,
    bool render_geometry
) {
    write_uncovered_receivers(page, report);
    write_reflection_placement(page, report);
    write_placement_failures(page, report, failed);
    page << ",\"gi\":";
    write_gi(page, bake);
    const auto island_path = bake / "placement-islands.json";

    const auto islands =
        std::filesystem::exists(island_path) ? bake_json::document(island_path) : json::Value{};
    page << ",\"islands\":"
         << (islands["islands"].is_array() ? bake_json::json_text(islands["islands"]) : "[]");
    page << ",\"island_samples\":"
         << (islands["samples"].is_array() ? bake_json::json_text(islands["samples"]) : "[]");
    page << ",\"evidence\":[";

    // The floor graph is shown when the inputs exist.
    if (report_exists(bake / "interior-inference.json")
        && std::filesystem::exists(bake / "seed-plan.json")) {
        write_floor_evidence(page, level, bake, islands);
    }

    write_playable_areas(page, level);
    write_medial(page, bake);
    page << ",\"spatial\":";
    embed_spatial_preview(page, bake / "spatial-watershed.json");
    page << ",\"surface_coverage\":"
         << (report["surface_coverage"].is_object()
                 ? bake_json::json_text(report["surface_coverage"])
                 : "null");
    write_profiles(page, level, bake);
    write_level_mesh(page, level);
    if (render_geometry) {
        write_render_mesh(page, level);
    }
}
}  // namespace

std::filesystem::path write_debug_preview(
    const std::filesystem::path& level,
    const std::filesystem::path& bake,
    bool generate_prototypes,
    bool render_geometry
) {
    const auto report_path = bake / "environment-placement-report.json";

    const auto report =
        report_exists(report_path) ? read_report_object(report_path) : json::Value{};
    const bool failed = !report["uncovered"].items().empty()
                        || report["locality_conflicts"].number() > 0
                        || report["ownership_conflicts"].number() > 0;

    // Failed bakes retain their actual placement state; unrelated prototype generation
    // must not prevent inspecting it or rerun expensive analysis just for this page.
    if (!failed && generate_prototypes) {
        write_debug_medial(level, bake);
        write_debug_spatial(level, bake);
    }

    constexpr std::string_view kMarker = "__BAKE_DATA__";
    constexpr auto kSplit = kDebugPreviewHtml.find(kMarker);

    static_assert(kSplit != std::string_view::npos);
    std::ostringstream page;

    page.imbue(std::locale::classic());
    page << std::setprecision(std::numeric_limits<double>::max_digits10);
    page << "<!doctype html>\n<meta charset=\"utf-8\">\n"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
            "<title>OpenRAC bake preview</title>\n"
         << kDebugPreviewHtml.substr(0, kSplit);
    write_bake_data(page, level, bake, report, failed, render_geometry);
    page << '}' << kDebugPreviewHtml.substr(kSplit + kMarker.size());

    const auto output = bake / "bake-preview.html";

    // A failed write is an error.
    if (const auto result = write_stage_file(output, page.view()); !result) {
        throw std::runtime_error(result.error().message);
    }

    return output;
}
}  // namespace openrac::lighting
