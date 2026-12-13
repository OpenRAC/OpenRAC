// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the spatial placement's debug report and puts it in the HTML preview.

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "enhanced/lighting/spatial_placement.h"
#include "enhanced/lighting/spatial_volume_fit.h"
#include "enhanced/lighting/spatial_watershed.h"
#include "enhanced/tools/baker/output/debug_preview.h"
#include "enhanced/tools/baker/output/environment_stage.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/tools/baker/sources/interior_inputs.h"

namespace openrac::lighting {
namespace {
std::string_view spatial_file_kind(std::ifstream& input) {
    std::array<char, 128> prefix;

    input.read(prefix.data(), prefix.size());
    const std::string_view text(prefix.data(), static_cast<std::size_t>(input.gcount()));

    // A read error is an error.
    if (input.bad()) {
        throw std::runtime_error("cannot read watershed debug output");
    }

    input.clear();
    input.seekg(0);

    // Only versioned JSON files have a kind.
    if (!text.starts_with("{\"version\":")) {
        return {};
    }

    // The layered watershed's report.
    if (text.find("\"placement_source\":\"layered_watershed\"") != std::string_view::npos) {
        return "layered_watershed";
    }

    // The prototype's report.
    if (text.find("\"placement_source\":\"prototype\"") != std::string_view::npos) {
        return "prototype";
    }

    return {};
}

void write_inline_json(std::ostream& out, std::string_view text) {
    // A JSON string containing HTML cannot end the surrounding data script.
    for (auto less = text.find('<'); less != std::string_view::npos; less = text.find('<')) {
        out << text.substr(0, less) << "\\u003c";
        text.remove_prefix(less + 1);
    }

    out << text;
}

// Returns true when `spatial_file` exists and is a layered watershed report, which is kept.
bool keeps_layered_report(const std::filesystem::path& spatial_file) {
    // A layered watershed report is kept as it is.
    if (std::filesystem::exists(spatial_file)) {
        std::ifstream input(spatial_file, std::ios::binary);
        const auto kind = spatial_file_kind(input);

        // Only a layered watershed report is kept.
        if (kind == "layered_watershed"
            || (kind.empty()
                && bake_json::document(spatial_file)["placement_source"].string()
                       == "layered_watershed")) {
            return true;
        }
    }

    return false;
}

// Returns the solid triangles of `collision`: its support triangles, without the water.
BakeScene solid_geometry(const std::vector<interiors::Triangle>& collision) {
    BakeScene geometry;

    // Visibility uses only support triangles.
    for (const auto& triangle : collision) {
        // Water interfaces are medium boundaries, not solid roofs.
        if (!triangle.support) {
            continue;  // Water interfaces are medium boundaries, not solid roofs.
        }

        BakeTriangle solid;

        solid.vertices = triangle.vertices;
        geometry.triangles.push_back(solid);
    }

    return geometry;
}
}  // namespace

void embed_spatial_preview(std::ostream& out, const std::filesystem::path& spatial_file) {
    // Without a spatial report the preview has none.
    if (!std::filesystem::exists(spatial_file)) {
        out << "null";
        return;
    }

    std::ifstream input(spatial_file, std::ios::binary);

    // A file without a kind is read as a whole document.
    if (spatial_file_kind(input).empty()) {
        write_inline_json(out, bake_json::json_text(bake_json::document(spatial_file)));
        return;
    }

    // The exporter already writes compact JSON. Copy it without materializing the graph
    // again, including older exports that exceed the general bake-input size limit.
    std::array<char, static_cast<std::size_t>(64 * 1024)> buffer;

    // Copy the file into the page in 64 KiB pieces.
    while (input.read(buffer.data(), buffer.size()) || input.gcount()) {
        write_inline_json(out, {buffer.data(), static_cast<std::size_t>(input.gcount())});
    }

    // A read that stopped early is an error.
    if (!input.eof() || input.bad()) {
        throw std::runtime_error("cannot read watershed debug output: " + spatial_file.string());
    }
}

void write_debug_spatial(const std::filesystem::path& level, const std::filesystem::path& bake) {
    // The debug report needs the islands and the floor inference.
    if (!std::filesystem::exists(bake / "placement-islands.json")
        || !std::filesystem::exists(bake / "interior-inference.json")) {
        return;
    }

    // A layered watershed report is kept as it is.
    if (keeps_layered_report(bake / "spatial-watershed.json")) {
        return;
    }

    const auto profile = load_level_bake_profile(level);
    const auto& settings = profile.activation.bake;
    const auto floors = read_environment_floors(bake, level, settings.traversal);
    const auto collision = load_coverage_collision(level);

    // The report needs the collision.
    if (!collision) {
        throw std::runtime_error(collision.error().message);
    }

    const auto geometry = solid_geometry(*collision);
    const bake_detail::SpatialWatershedSettings options;
    bake_detail::SpatialPlacement placement;

    placement.field = bake_detail::build_spatial_watershed(geometry, floors, settings, options);
    const auto& field = placement.field;
    const float outdoor_height = settings.traversal.player_height * options.air_height_scale * 3;

    const auto reflection_tops = bake_detail::spatial_reflection_coverage_tops(
        geometry, field, outdoor_height, settings.ray_bias
    );
    placement.air_height = settings.traversal.player_height * options.air_height_scale;
    placement.gi.settings.kind = bake_detail::SpatialVolumeKind::Gi;
    {
        const bake_detail::SpatialVolumeFitData fit_data(field);
        placement.gi = bake_detail::fit_spatial_volumes(fit_data, placement.gi.settings);
        placement.reflection = bake_detail::fit_spatial_volumes(fit_data, {});
        bake_detail::extend_spatial_reflection_coverage(
            fit_data, placement.reflection, reflection_tops
        );
    }
    write_spatial_placement(bake, placement, false);
}

namespace {
constexpr unsigned kConnectionChunkCells = 4096;
constexpr std::string_view kBase64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void append_word(std::string& bytes, std::uint32_t word) {
    // Little-endian bytes of the word.
    for (unsigned shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<char>((word >> shift) & 255));
    }
}

void write_base64(std::ostream& out, std::string_view bytes) {
    std::string encoded;

    encoded.reserve((bytes.size() + 2) / 3 * 4);

    // Encode three bytes at a time into four characters.
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const auto size = bytes.size() - i;
        const auto a = static_cast<unsigned char>(bytes[i]);
        const auto b = size > 1 ? static_cast<unsigned char>(bytes[i + 1]) : 0u;
        const auto c = size > 2 ? static_cast<unsigned char>(bytes[i + 2]) : 0u;

        encoded += kBase64[a >> 2];
        encoded += kBase64[((a & 3) << 4) | (b >> 4)];
        encoded += size > 1 ? kBase64[((b & 15) << 2) | (c >> 6)] : '=';
        encoded += size > 2 ? kBase64[c & 63] : '=';
    }

    out << encoded;
}

// Returns the FNV-1a hash of the cell count and every link of `field`, which names its
// connection folder.
std::uint64_t connections_key(const bake_detail::SpatialWatershed& field) {
    // Content-specific paths let older previews keep their own graph across rebakes. Publish
    // the JSON that references this directory only after all the chunks have been written.
    std::uint64_t key = 0xCBF29CE484222325ull;

    const auto mix = [&](std::uint32_t word) {
        key = (key ^ word) * 0x100000001B3ull;
    };
    mix(unsigned(field.cells.size()));
    const auto link_count = field.link_count();

    // Mix every link into the report's hash.
    for (unsigned id = 0; id < link_count; ++id) {
        const auto link = field.link(id);

        mix(link.a);
        mix(link.b);
        mix(std::bit_cast<std::uint32_t>(field.clearance(link)));
    }

    return key;
}

// Appends the neighbours of cell `i` to `bytes`: the earlier ones sorted, then the later ones.
void append_neighbours(std::string& bytes, const bake_detail::SpatialWatershed& field, unsigned i) {
    std::vector<unsigned> earlier;

    // Collect the earlier neighbours.
    for (const auto other : field.neighbours(i)) {
        // Only earlier ones.
        if (other < i) {
            earlier.push_back(other);
        }
    }

    // Match the legacy JSON edge iteration order for copied neighbour lists.
    std::sort(earlier.begin(), earlier.end());

    // Write them in order.
    for (const auto other : earlier) {
        append_word(bytes, other);
    }

    // Then the later neighbours.
    for (const auto other : field.neighbours(i)) {
        // Only later ones.
        if (other > i) {
            append_word(bytes, other);
        }
    }
}

// Returns the bytes of the connection chunk of cells `first` to `end`: the cells' offsets, their
// neighbours and the clearance of each link.
std::string connection_chunk(
    const bake_detail::SpatialWatershed& field, unsigned first, unsigned end
) {
    const auto base = field.offsets[first];
    std::string bytes;

    const unsigned words = end - first + 1 + 2 * (field.offsets[end] - base);
    const unsigned reserved = 4 * words;

    bytes.reserve(reserved);

    // Each cell's offset into the chunk's neighbour list.
    for (auto i = first; i <= end; ++i) {
        append_word(bytes, field.offsets[i] - base);
    }

    // Each cell's earlier neighbours, then its later ones.
    for (auto i = first; i < end; ++i) {
        append_neighbours(bytes, field, i);
    }

    // Store edge clearance once, in cell order for edges directed to higher cell IDs.
    for (auto i = first; i < end; ++i) {
        // Each link's clearance, written once from its first cell.
        for (const auto id : field.incident_links(i)) {
            const auto link = field.link(id);

            // Only from the link's first cell.
            if (link.a == i) {
                append_word(bytes, std::bit_cast<std::uint32_t>(field.clearance(link)));
            }
        }
    }

    return bytes;
}

// Writes the connections of `field` as script chunks in a folder of `bake` named by their hash,
// and returns the folder's name. Throws when a write fails.
std::string write_spatial_connections(
    const std::filesystem::path& bake, const bake_detail::SpatialWatershed& field
) {
    const auto name = std::format("spatial-connections-{:016x}", connections_key(field));

    std::filesystem::create_directory(bake / name);

    // Write the connections in chunks of cells.
    for (unsigned first = 0; first < field.cells.size(); first += kConnectionChunkCells) {
        const auto end = std::min(unsigned(field.cells.size()), first + kConnectionChunkCells);
        const auto bytes = connection_chunk(field, first, end);
        const auto chunk = first / kConnectionChunkCells;

        const auto result =
            write_stage_stream(bake / name / std::format("{}.js", chunk), [&](std::ostream& out) {
                out << "globalThis.openracWatershedConnections(\"" << name << "\"," << chunk
                    << ",\"";
                write_base64(out, bytes);
                out << "\");\n";
            });

        // A failed write is an error.
        if (!result) {
            throw std::runtime_error(result.error().message);
        }
    }

    return name;
}

// Writes `p` as a JSON array of three numbers.
void write_point(std::ostream& out, Float3 p) {
    out << '[' << p[0] << ',' << p[1] << ',' << p[2] << ']';
}

// Writes the report's settings and counts up to the start of its spans list.
void write_spatial_header(
    std::ostream& out,
    const bake_detail::SpatialPlacement& placement,
    bool production,
    std::string_view connections
) {
    const auto& field = placement.field;
    const bake_detail::SpatialWatershedSettings options;

    out << "{\"version\":3,\"experimental\":" << (production ? "false" : "true")
        << ",\"placement_source\":\"" << (production ? "layered_watershed" : "prototype")
        << "\",\"representation\":\"sparse_layered_receiver_"
           "spans\","
        << "\"horizontal_step\":" << options.horizontal_step
        << ",\"vertical_step\":" << options.vertical_step
        << ",\"air_height\":" << placement.air_height
        << ",\"maximum_height\":" << options.maximum_height
        << ",\"relative_prominence\":" << options.relative_prominence
        << ",\"visibility_radius\":" << options.visibility_radius
        << ",\"visibility_split_gain\":" << options.visibility_split_gain
        << ",\"components\":" << field.components << ",\"raw_peaks\":" << field.raw_peaks
        << ",\"rejected_spans\":" << field.rejected_spans
        << ",\"edge_count\":" << field.link_count() << ",\"connections\":{\"directory\":\""
        << connections << "\",\"cells_per_chunk\":" << kConnectionChunkCells << "},\"spans\":[";
}

// Writes the spans of `field`.
void write_spans(std::ostream& out, const bake_detail::SpatialWatershed& field) {
    // Write each span.
    for (unsigned i = 0; i < field.spans.size(); ++i) {
        const auto& s = field.spans[i];

        out << (i ? ",{" : "{") << "\"floor\":";
        write_point(out, s.floor);
        out << ",\"up\":";
        write_point(out, s.up);
        out << ",\"height_offset\":" << s.height_offset;
        out << ",\"bottom\":" << s.bottom << ",\"top\":" << s.top << ",\"ceiling\":";

        // An open span has no ceiling.
        if (s.ceiling) {
            out << *s.ceiling;
        } else {
            out << "null";
        }

        out << ",\"underwater\":" << (s.underwater ? "true" : "false")
            << ",\"bounded_top\":" << (s.capped ? "true" : "false") << ",\"sources\":[";

        // Write the span's sources.
        for (unsigned j = 0; j < s.sources.size(); ++j) {
            out << (j ? "," : "") << s.sources[j];
        }

        out << "]}";
    }
}

// Writes the cells and the basins of `field`.
void write_cells_and_basins(std::ostream& out, const bake_detail::SpatialWatershed& field) {
    out << "],\"cells\":[";

    // Write each cell.
    for (unsigned i = 0; i < field.cells.size(); ++i) {
        const auto& c = field.cells[i];

        out << (i ? ",[" : "[") << c.position[0] << ',' << c.position[1] << ',' << c.position[2]
            << ',' << c.span << ',' << c.basin << ',' << c.lateral_clearance << ',' << c.component
            << ']';
    }

    out << "],\"basins\":[";

    // Write each basin.
    for (unsigned i = 0; i < field.basins.size(); ++i) {
        const auto& b = field.basins[i];

        out << (i ? ",{" : "{") << "\"centre\":";
        write_point(out, b.centre);
        out << ",\"minimum\":";
        write_point(out, b.minimum);
        out << ",\"maximum\":";
        write_point(out, b.maximum);
        out << ",\"peak_clearance\":" << b.peak_clearance << ",\"seed_cell\":" << b.seed_cell
            << ",\"support_length\":" << b.support_length
            << ",\"support_width\":" << b.support_width
            << ",\"watershed_parent\":" << b.watershed_parent
            << ",\"watershed_peak_clearance\":" << b.watershed_peak_clearance
            << ",\"relative_prominence\":" << b.relative_prominence
            << ",\"salience\":" << b.salience << ",\"cells\":" << b.cells
            << ",\"component\":" << b.component
            << ",\"underwater\":" << (b.underwater ? "true" : "false") << '}';
    }
}

// Writes the portals of `field`.
void write_portals(std::ostream& out, const bake_detail::SpatialWatershed& field) {
    out << "],\"portals\":[";

    // Write each portal.
    for (unsigned i = 0; i < field.portals.size(); ++i) {
        const auto& p = field.portals[i];

        out << (i ? ",{" : "{") << "\"a\":" << p.a << ",\"b\":" << p.b << ",\"centre\":";
        write_point(out, p.centre);
        out << ",\"saddle_clearance\":" << p.saddle_clearance
            << ",\"connections\":" << p.connections << ",\"crossings\":[";

        // Write the portal's crossings.
        for (unsigned j = 0; j < p.crossings.size(); ++j) {
            const auto [a, b] = p.crossings[j];
            out << (j ? ",[" : "[") << a << ',' << b << ']';
        }

        out << "]}";
    }
}

// Writes `points` as a comma-separated list of JSON points.
void write_points(std::ostream& out, std::span<const Float3> points) {
    // Write each point.
    for (unsigned j = 0; j < points.size(); ++j) {
        if (j) {
            out << ',';
        }

        write_point(out, points[j]);
    }
}

// Writes one visibility split with its landmarks, their normals and its samples.
void write_visibility_split(std::ostream& out, const bake_detail::SpatialVisibilitySplit& split) {
    out << "\"watershed_parent\":" << split.parent << ",\"a\":" << split.a << ",\"b\":" << split.b
        << ",\"before\":" << split.before << ",\"after\":" << split.after
        << ",\"gain\":" << split.before - split.after << ",\"landmarks\":[";
    // Write the split's landmarks.
    write_points(out, split.landmarks);
    out << "],\"landmark_normals\":[";
    // Write the landmarks' normals.
    write_points(out, split.landmark_normals);
    out << "],\"samples\":[";

    // Write the split's samples.
    for (unsigned j = 0; j < split.samples.size(); ++j) {
        const auto& sample = split.samples[j];

        out << (j ? ",{" : "{") << "\"cell\":" << sample.cell << ",\"basin\":" << sample.basin
            << ",\"visible\":[";

        // Write what the sample sees.
        for (unsigned k = 0; k < sample.visible.size(); ++k) {
            out << (k ? "," : "") << sample.visible[k];
        }

        out << "]}";
    }

    out << "]}";
}

// Writes the visibility splits and assessments of `field`.
void write_visibility(std::ostream& out, const bake_detail::SpatialWatershed& field) {
    out << "],\"visibility_splits\":[";

    // Write each visibility split.
    for (unsigned i = 0; i < field.visibility_splits.size(); ++i) {
        out << (i ? ",{" : "{");
        write_visibility_split(out, field.visibility_splits[i]);
    }

    out << "],\"visibility_assessments\":[";

    // Write each visibility assessment.
    for (unsigned i = 0; i < field.visibility_assessments.size(); ++i) {
        const auto& a = field.visibility_assessments[i];

        out << (i ? ",{" : "{") << "\"basin\":" << a.basin << ",\"before\":" << a.before
            << ",\"proposed\":" << a.proposed << ",\"after\":" << a.after << '}';
    }
}

// Writes the eight corners of volume `v` in world space.
void write_world_corners(std::ostream& out, const bake_detail::SpatialFittedVolume& v) {
    // Write the volume's eight corners in world space.
    for (unsigned c = 0; c < 8; ++c) {
        Float3 p{};

        // The corner's offset per axis.
        for (unsigned k = 0; k < 3; ++k) {
            // The far side on this axis.
            if (c & (1 << k)) {
                p[k] = v.extent[k];
            }
        }

        p = v.frame.to_world(p);

        // Move the corner to the volume's origin.
        for (unsigned k = 0; k < 3; ++k) {
            p[k] += v.origin[k];
        }

        // Separate the corners.
        if (c) {
            out << ',';
        }

        write_point(out, p);
    }
}

// Writes one fitted volume `v` with its frame, scores, corners and cells.
void write_fitted_volume(std::ostream& out, const bake_detail::SpatialFittedVolume& v) {
    out << "\"basin\":" << v.basin << ",\"origin\":";
    write_point(out, v.origin);
    out << ",\"extent\":";
    write_point(out, v.extent);
    out << ",\"representative\":";
    write_point(out, v.representative);
    out << ",\"axis\":[" << v.frame.axis[0] << ',' << v.frame.axis[1] << "],\"pitch\":["
        << v.frame.pitch[0] << ',' << v.frame.pitch[1] << "],\"roll\":[" << v.frame.roll[0] << ','
        << v.frame.roll[1] << "],\"dimensions\":[" << v.dimensions[0] << ',' << v.dimensions[1]
        << ',' << v.dimensions[2] << "],\"score\":" << v.score << ",\"volume\":" << v.volume
        << ",\"coverage_growth\":" << v.coverage_growth
        << ",\"estimated_foreign_volume\":" << v.foreign_volume
        << ",\"estimated_occupied_volume\":" << std::min(v.volume, v.occupied_volume)
        << ",\"feasible\":" << (v.feasible ? "true" : "false") << ",\"world_corners\":[";
    write_world_corners(out, v);
    out << "],\"cells\":[";

    // Write the volume's cells.
    for (unsigned j = 0; j < v.cells.size(); ++j) {
        out << (j ? "," : "") << v.cells[j];
    }

    out << "]}";
}

// Writes one volume fit `plan`, marked experimental unless the report is `production`.
void write_volume_fit(
    std::ostream& out, const bake_detail::SpatialVolumePlan& plan, bool production
) {
    const auto& fit_options = plan.settings;

    out << "\"experimental\":" << (production ? "false" : "true") << ",\"covered\":" << plan.covered
        << ",\"uncovered\":" << plan.uncovered << ",\"over_budget\":" << plan.over_budget
        << ",\"estimated_probes\":" << plan.estimated_probes
        << ",\"volume_limit_exceeded\":" << (plan.volume_limit_exceeded ? "true" : "false")
        << ",\"single_box_volume\":" << plan.single_box_volume
        << ",\"fitted_volume\":" << plan.fitted_volume << ",\"padding\":" << fit_options.padding
        << ",\"spacing\":";
    write_point(out, fit_options.spacing);
    out << ",\"maximum_dimension\":" << fit_options.maximum_dimension
        << ",\"maximum_extent\":" << fit_options.maximum_extent << ",\"volumes\":[";

    // Write each volume.
    for (unsigned i = 0; i < plan.volumes.size(); ++i) {
        out << (i ? ",{" : "{");
        write_fitted_volume(out, plan.volumes[i]);
    }

    out << "]}";
}

// Writes the whole spatial report of `placement`, naming the `connections` folder.
void write_spatial_json(
    std::ostream& out,
    const bake_detail::SpatialPlacement& placement,
    bool production,
    std::string_view connections
) {
    const auto& field = placement.field;

    out.imbue(std::locale::classic());
    out << std::setprecision(8);
    write_spatial_header(out, placement, production, connections);
    write_spans(out, field);
    write_cells_and_basins(out, field);
    write_portals(out, field);
    write_visibility(out, field);
    out << "],\"gi_rejected\":" << (placement.gi_rejected ? "true" : "false")
        << ",\"volume_fits\":{";

    // Write the reflection fit, then the GI fit.
    for (unsigned kind = 0; kind < 2; ++kind) {
        out << (kind ? ",\"gi\":{" : "\"reflection\":{");
        write_volume_fit(out, kind ? placement.gi : placement.reflection, production);
    }

    out << "}}\n";
}
}  // namespace

void write_spatial_placement(
    const std::filesystem::path& bake,
    const bake_detail::SpatialPlacement& placement,
    bool production
) {
    const auto connections = write_spatial_connections(bake, placement.field);

    const auto result = write_stage_stream(bake / "spatial-watershed.json", [&](std::ostream& out) {
        write_spatial_json(out, placement, production, connections);
    });

    // A failed write is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}
}  // namespace openrac::lighting
