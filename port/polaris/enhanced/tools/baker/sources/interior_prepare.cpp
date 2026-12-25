// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native interior preparation: stage caching, bounded source plans and preservation of authored overrides.

#include "polaris/enhanced/tools/baker/sources/interior_prepare.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>

#include "assets/disc/checksum.h"
#include "common/json.h"
#include "common/log.h"
#include "common/profiler.h"
#include "polaris/enhanced/lighting/interior_lights.h"
#include "polaris/enhanced/tools/baker/output/report_storage.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"
#include "polaris/enhanced/tools/baker/sources/interior_sources.h"
#include "polaris/enhanced/tools/baker/sources/interior_stage.h"

namespace openrac::lighting {
namespace {
// The brightest ceiling light of a level lit by its placed mobys. Up Your Arsenal's halls are tall:
// the common limit of 12 leaves the floor of Starship Phoenix's bridge at half its light.
constexpr float kPlacedCeilingLimit = 48;

// One authored endpoint mood, before the existing lighting module converts it to linear radiance.
struct Mood {
    int light = 0;                                  // Authored light-set ID.
    std::array<unsigned, 3> ambient{};              // Encoded ambient RGB bytes.
    interiors::Point up{0, 0, 1};                   // Ceiling search axis.
    std::optional<CeilingLightSettings> ceiling{};  // Optional per-seed ceiling settings.
    bool operator==(const Mood&) const = default;
};

// Omit unset new controls so old generated plans and default cache keys remain stable.
void append_ceiling_extras(std::string& json, const CeilingLightSettings& settings) {
    if (settings.colour) {
        const auto& rgb = *settings.colour;

        json += std::format(R"(,"colour":[{},{},{}])", rgb[0], rgb[1], rgb[2]);
    }

    if (settings.intensity != 1) {
        json += std::format(R"(,"intensity":{})", settings.intensity);
    }

    if (settings.upward_scale != 0) {
        json += std::format(R"(,"upward_scale":{})", settings.upward_scale);
    }

    if (settings.downward_scale != 1) {
        json += std::format(R"(,"downward_scale":{})", settings.downward_scale);
    }

    if (settings.downward_offset != 0) {
        json += std::format(R"(,"downward_offset":{})", settings.downward_offset);
    }

    if (settings.min_clearance != kDefaultCeilingLightClearance) {
        json += std::format(R"(,"min_clearance":{})", settings.min_clearance);
    }
}

std::string ceiling_settings(const CeilingLightSettings& settings) {
    auto json = std::format(
        R"({{"ceiling_limit":{},"ceiling_strength":{},"half_extent":{},)"
        R"("separation":{},"max_height":{},"intensity":{},"upward_scale":{},"colour":)",
        settings.ceiling_limit,
        settings.ceiling_strength,
        settings.half_extent,
        settings.separation,
        settings.max_height,
        settings.intensity,
        settings.upward_scale
    );

    if (settings.colour) {
        const auto& rgb = *settings.colour;

        json += std::format("[{},{},{}]", rgb[0], rgb[1], rgb[2]);
    } else {
        json += "null";
    }

    json += std::format(
        R"(,"min_clearance":{},"downward_offset":{},"downward_scale":{}}})",
        settings.min_clearance,
        settings.downward_offset,
        settings.downward_scale
    );

    return json;
}

// Describes the existing native default source controls, avoiding another copy of their constants.
std::string source_settings(const InteriorLightSettings& settings = {}) {
    auto json = std::format(
        "{{\"emitter_boost\":{},\"emission_limit\":{},\"point_limit\":{},\"ceiling_limit\":{},"
        "\"ceiling_strength\":{},\"half_extent\":{},\"separation\":{},\"max_height\":{},"
        "\"max_lights\":{},\"max_per_region\":{}",
        settings.emitter_boost,
        settings.emission_limit,
        settings.point_limit,
        settings.ceiling_limit,
        settings.ceiling_strength,
        settings.half_extent,
        settings.separation,
        settings.max_height,
        settings.max_lights,
        settings.max_per_region
    );
    append_ceiling_extras(json, settings);
    json += '}';

    return json;
}

// Reads required authored input; malformed explicit source files are never silently replaced.
json::Value read_json(const std::filesystem::path& path) {
    json::Value value;
    std::string error;

    // Missing optional files are represented by null, not by an authored override.
    if (!std::filesystem::exists(path)) {
        return value;
    }

    // A file that does not parse is an error.
    if (!json::parse_file(path.string(), value, error)) {
        throw std::runtime_error(error);
    }

    return value;
}

// Reads a finite three-component authoring coordinate.
interiors::Point read_point(const json::Value& value) {
    // A point has three coordinates.
    if (value.items().size() != 3) {
        throw std::runtime_error("lighting-environments.json requires three coordinates per point");
    }

    interiors::Point point{};

    // Each coordinate is finite and fits a float.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double component = value[axis].number(std::numeric_limits<double>::quiet_NaN());

        // A bad coordinate is a bad file.
        if (!std::isfinite(component) || std::abs(component) > std::numeric_limits<float>::max()) {
            throw std::runtime_error("lighting-environments.json contains an invalid coordinate");
        }

        point[axis] = static_cast<float>(component);
    }

    return point;
}

// Reads a bounded integer without silently truncating an authored value.
int read_integer(const json::Value& value, int maximum) {
    const double number = value.number(-1);

    // A whole number from 0 to the maximum.
    if (!(number >= 0 && number <= maximum && std::floor(number) == number)) {
        throw std::runtime_error("lighting-environments.json contains an invalid light or colour");
    }

    return static_cast<int>(number);
}

// A named frame owns one normalized deck normal shared by all its sources.
struct AuthoredFrame {
    unsigned id;          // Zero is reserved for the implicit world frame.
    interiors::Point up;  // Unit deck normal.
};

// Reads the named frames of the authoring `data`, each with its id and unit deck normal.
std::map<std::string, AuthoredFrame> read_frames(const json::Value& data) {
    const auto& definitions = data["frames"];

    // Frames are an object when given.
    if (!definitions.is_null() && !definitions.is_object()) {
        throw std::runtime_error("lighting-environments.json frames must be an object");
    }

    std::map<std::string, AuthoredFrame> frames;

    // Read each named frame.
    for (const auto& [name, definition] : definitions.members()) {
        const auto up = read_point(definition["up"]);
        const auto length = std::hypot(up[0], up[1], up[2]);

        // A frame has a name and an up vector that points up.
        if (name.empty() || !std::isfinite(length) || up[2] <= 0 || length < 1e-6f) {
            throw std::runtime_error(
                "lighting-environments.json frame requires a name and an upward vector"
            );
        }

        const auto id = static_cast<unsigned>(frames.size()) + 1;

        frames.emplace(name, AuthoredFrame{id, {up[0] / length, up[1] / length, up[2] / length}});
    }

    return frames;
}

// Adds the barrier triangles of the authoring `data` to `settings`.
void read_barriers(const json::Value& data, interiors::Settings& settings) {
    unsigned barrier_index = 0;

    // Read each barrier triangle.
    for (const auto& triangle : data["barriers"].items()) {
        // A triangle has three corners.
        if (triangle.items().size() != 3) {
            throw std::runtime_error("lighting-environments.json barriers require three vertices");
        }

        const auto a = read_point(triangle[0]);
        const auto b = read_point(triangle[1]);
        const auto c = read_point(triangle[2]);

        const std::array<double, 3> u{
            double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]
        };
        const std::array<double, 3> v{
            double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]
        };

        // A zero-area triangle is an error.
        if (u[1] * v[2] == u[2] * v[1] && u[2] * v[0] == u[0] * v[2]
            && u[0] * v[1] == u[1] * v[0]) {
            throw std::runtime_error(
                std::format("lighting-environments.json barrier {} has zero area", barrier_index)
            );
        }

        settings.lighting_barriers.push_back({{a, b, c}, false});
        ++barrier_index;
    }
}

// Returns the frame `source` names in `frames`, or the world frame when it names none.
AuthoredFrame source_frame(
    const json::Value& source, const std::map<std::string, AuthoredFrame>& frames
) {
    AuthoredFrame frame{0, {0, 0, 1}};

    // A source's up vector belongs in a named frame.
    if (!source["up"].is_null()) {
        throw std::runtime_error("lighting-environments.json source up belongs in a named frame");
    }

    // A source may name its frame.
    if (!source["frame"].is_null()) {
        const auto found = frames.find(source["frame"].string());

        // The frame must exist.
        if (found == frames.end()) {
            throw std::runtime_error(
                "lighting-environments.json source refers to an unknown frame"
            );
        }

        frame = found->second;
    }

    return frame;
}

// Reads ceiling or mood seeds using the same frame, light set and tuning controls.
void read_sources(
    const json::Value& sources,
    const std::map<std::string, AuthoredFrame>& frames,
    std::vector<interiors::LightingSource>& output,
    const CeilingLightSettings& defaults
) {
    // Read each source.
    for (const auto& source : sources.items()) {
        const auto& ambient = source["ambient"];

        // Ambient is three RGB bytes.
        if (ambient.items().size() != 3) {
            throw std::runtime_error("lighting-environments.json ambient requires three RGB bytes");
        }

        const AuthoredFrame frame = source_frame(source, frames);
        std::optional<CeilingLightSettings> ceiling;

        if (!source["ceiling"].is_null()) {
            auto resolved = read_ceiling_light_settings(source["ceiling"], defaults);

            if (resolved != defaults) {
                ceiling = resolved;
            }
        }

        output.push_back(
            {read_point(source["position"]),
             read_integer(source["light"], kInteriorLightSetCount - 1),
             {static_cast<unsigned>(read_integer(ambient[0], 255)),
              static_cast<unsigned>(read_integer(ambient[1], 255)),
              static_cast<unsigned>(read_integer(ambient[2], 255))},
             frame.up,
             frame.id,
             ceiling}
        );
    }
}

// The authored spatial evidence and ceiling light placement controls for a level.
struct InteriorAuthoring {
    interiors::Settings inference;
    InteriorLightSettings lights;
    std::vector<interiors::LightingSource> ceiling_seeds;
};

// Reads lighting-only polygons, enclosed-air mood sources and their light placement settings.
InteriorAuthoring read_authoring(const std::filesystem::path& path) {
    InteriorAuthoring authoring;

    // Without the file the defaults are used.
    if (!std::filesystem::exists(path)) {
        return authoring;
    }

    const auto data = read_json(path);

    // The file is version 1 with barriers and sources.
    if (data["version"].number() != 1 || !data["barriers"].is_array()
        || !data["sources"].is_array()) {
        throw std::runtime_error(
            "lighting-environments.json requires version 1, barriers and sources"
        );
    }

    const auto frames = read_frames(data);

    read_barriers(data, authoring.inference);

    // Unspecified controls keep the same defaults as a prepared sidecar.
    if (!data["settings"].is_null()) {
        authoring.lights = read_interior_light_settings(data["settings"]);
    }

    read_sources(data["sources"], frames, authoring.inference.lighting_sources, authoring.lights);

    const auto& ceiling_seeds = data["ceiling_seeds"];

    if (!ceiling_seeds.is_null()) {
        if (!ceiling_seeds.is_array()
            || ceiling_seeds.items().size() > kMaximumInteriorLightsPerRegion) {
            throw std::runtime_error(
                "lighting-environments.json requires a bounded ceiling_seeds array"
            );
        }

        read_sources(ceiling_seeds, frames, authoring.ceiling_seeds, authoring.lights);
    }

    return authoring;
}

// Separates this stage's cache from transport rebuilds and captures default source changes.
std::string generation_identity(
    std::string_view source, const std::filesystem::path& authoring, bool placed_lighting
) {
    assets::disc::Sha256 hash;

    hash.update(source);

    // Keep the established cache identity for levels without authoring.
    if (std::filesystem::exists(authoring)) {
        hash.update("lighting-environments-v5");
        bake_json::hash_file(hash, authoring);
    }

    hash.update(interior_stage_profile());
    hash.update(source_settings());
    // Bump the domain when native input decoding or source-plan selection changes.
    hash.update("native-interior-preparation-v1");

    if (placed_lighting) {
        hash.update(std::format("placed-lighting-v{}", kPlacedLightingRevision));
    }

    return assets::disc::to_hex(hash.finish());
}

// Associates stable inference labels with their agreeing authored endpoint moods.
std::map<unsigned, Mood> label_moods(
    const InteriorInput& input, const interiors::Settings& settings, const interiors::Result& result
) {
    std::map<unsigned, Mood> labels;

    // Give each seed's label the mood of its transition.
    for (const auto& seed : result.seeds) {
        const auto found = std::find_if(
            input.transitions.begin(), input.transitions.end(), [&](const auto& transition) {
                return transition.id == seed.transition;
            }
        );

        // Inference must retain valid references to the authored transition endpoints.
        if (found == input.transitions.end() || seed.side >= found->light.size()) {
            throw std::runtime_error("invalid inferred lighting endpoint");
        }

        const Mood mood{found->light[seed.side], found->ambient[seed.side]};
        const auto previous = labels.find(seed.label);

        // Conflicting labels cannot supply a reliable room mood.
        if (previous != labels.end() && previous->second != mood) {
            throw std::runtime_error("conflicting inference label");
        }

        labels[seed.label] = mood;
    }

    // Then each source's label its own mood.
    for (std::size_t index = 0; index < result.source_labels.size(); ++index) {
        const unsigned label = result.source_labels[index];

        // Only sources that reached a label.
        if (label != ~0u) {
            const auto& source = settings.lighting_sources[index];

            labels.emplace(label, Mood{source.light, source.ambient, source.up, source.ceiling});
        }
    }

    // And each placed source's.
    for (std::size_t index = 0; index < result.placed_labels.size(); ++index) {
        const unsigned label = result.placed_labels[index];

        if (label != ~0u) {
            const auto& source = settings.placed_sources[index];

            labels.emplace(label, Mood{source.light, source.ambient, source.up, source.ceiling});
        }
    }

    return labels;
}

// Keeps the established low-sky, unambiguous-component rule for generated interior sources.
std::string source_plan(
    const InteriorInput& input, const InteriorAuthoring& authoring, const interiors::Result& result
) {
    const auto labels = label_moods(input, authoring.inference, result);
    std::ostringstream out;

    // Nine digits retain the native float positions without serialisation loss.
    out.precision(9);
    out << "{\"version\":1,\"level\":" << input.level << ",\"source_sha256\":\""
        << input.source_sha256
        << "\",\"generator\":\"openrac-interiors-v1\",\"generation_sha256\":\""
        << input.generation_sha256 << "\",\"settings\":" << source_settings(authoring.lights)
        << ",\"samples\":[";
    bool first = true;

    const auto write_seed = [&](interiors::Point position,
                                std::size_t region,
                                const Mood& mood,
                                bool authored_anchor = false) {
        if (!first) {
            out << ',';
        }

        first = false;
        out << "{\"position\":[" << position[0] << ',' << position[1] << ',' << position[2]
            << "],\"region\":" << region << ",\"light_set\":" << mood.light << ",\"ambient\":["
            << mood.ambient[0] << ',' << mood.ambient[1] << ',' << mood.ambient[2] << ']';

        if (mood.up != interiors::Point{0, 0, 1}) {
            out << ",\"up\":[" << mood.up[0] << ',' << mood.up[1] << ',' << mood.up[2] << ']';
        }

        if (mood.ceiling) {
            out << R"(,"ceiling":)" << ceiling_settings(*mood.ceiling);
        }

        if (authored_anchor) {
            out << R"(,"authored_anchor":true)";
        }

        out << '}';
    };

    // Direct anchors get a chance to fit before inferred floor samples claim nearby space.
    for (const auto& seed : authoring.ceiling_seeds) {
        write_seed(
            seed.position,
            result.regions.size(),
            {seed.light, seed.ambient, seed.up, seed.ceiling},
            true
        );
    }

    // Write each cell.
    for (std::size_t i = 0; i < result.cells.size(); ++i) {
        const auto& cell = result.cells[i];
        const auto& region = result.regions.at(cell.component);

        const unsigned authored = result.source_cell_labels.empty()
                                      ? interiors::kUnreachedSourceCell
                                      : result.source_cell_labels[i];
        unsigned label = authored == interiors::kUnreachedSourceCell && region.labels.size() == 1
                             ? region.labels.front()
                             : authored;

        // The light of the nearest placed object stands in where nothing authored says more.
        if (label == interiors::kUnreachedSourceCell && region.labels.empty()
            && !result.placed_cell_labels.empty()) {
            label = result.placed_cell_labels[i];
        }

        // Sky exposure above one fifth or conflicting labels do not establish an interior mood.
        if (cell.sky > .2f || label == interiors::kUnreachedSourceCell
            || label == interiors::kConflictingSourceCell) {
            continue;
        }

        write_seed(cell.position, cell.component, labels.at(label));
    }

    out << "]}\n";

    return out.str();
}

// Existing reports are reusable only with matching source/algorithm identity and geometry diagnostics.
bool current_reports(const std::filesystem::path& output, std::string_view identity) {
    // Unreadable cached reports are regenerated.
    try {
        const auto report = read_report_object(output / "interior-inference.json");

        if (report["format"].number() != 1 || !report["cells"].is_array()
            || report["generation_sha256"].string() != identity) {
            return false;
        }

        const auto geometry = read_report_object(output / "interior-input.json");

        return geometry["format"].number() == 1 && geometry["triangles"].is_array()
               && geometry["source_sha256"].string() == report["source_sha256"].string();
    } catch (const std::exception&) {
        return false;
    }
}

// Requires a successful native stage before its dependent output may be published.
void checked(Result<void> result) {
    // A failed write leaves the previous verified output intact.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

// True when this tool writes the level's source plan: `generate_sources` is set, the `authored`
// file is absent or generated, and the `previous` sidecar is absent or generated.
bool owns_sources(const json::Value& authored, const json::Value& previous, bool generate_sources) {
    const bool explicit_sources =
        !authored.is_null() && authored["generator"].string() != "openrac-interiors-v1";

    return generate_sources && !explicit_sources
           && (previous.is_null() || previous["generator"].string() == "openrac-interiors-v1");
}

// Warns for each authored source of `result` that reached no enclosed air.
void warn_unreached_sources(const interiors::Result& result) {
    // Check each source.
    for (std::size_t index = 0; index < result.source_labels.size(); ++index) {
        // Warn for each source that reached no enclosed air.
        if (result.source_labels[index] == ~0u) {
            log::warn("lighting-environments.json source {} did not reach enclosed air", index);
        }
    }
}

// Writes the generated `plan` to `sidecar`; true when its bytes differ from the file there.
bool publish_plan(const std::filesystem::path& sidecar, const std::string& plan) {
    assets::disc::Sha256 digest;

    digest.update(plan);
    const bool changed = !std::filesystem::is_regular_file(sidecar)
                         || bake_json::file_hash(sidecar) != assets::disc::to_hex(digest.finish());

    checked(write_stage_file(sidecar, plan));

    return changed;
}
}  // namespace

Result<bool> prepare_level_interiors(
    const std::filesystem::path& level,
    const std::filesystem::path& gameplay,
    const std::filesystem::path& output,
    bool generate_sources,
    const std::filesystem::path& overrides
) {
    // Any failure is returned as the preparation's error.
    try {
        const profiling::Zone zone("Prepare level interiors");
        const auto source = interior_source_identity(level, gameplay, overrides);

        // The source must identify.
        if (!source) {
            return unexpected(source.error());
        }

        const auto authoring = level / "lighting-environments.json";
        const bool placed_lighting =
            uses_placed_lighting(bake_json::document(level / "manifest.json")["game"].string());
        const auto generation = generation_identity(*source, authoring, placed_lighting);
        const auto original = level / "probe-interiors.json";
        const auto sidecar = (overrides.empty() ? level : output) / "probe-interiors.json";
        const auto previous = read_json(sidecar);
        const auto authored = read_json(original);

        const bool owned = owns_sources(authored, previous, generate_sources);

        // Explicit overrides remain authoritative; report reuse still requires current geometry.
        if (current_reports(output, generation)
            && (!owned || previous["generation_sha256"].string() == generation)) {
            return false;
        }

        auto input = load_interior_input(level, gameplay, overrides);

        // The input must load.
        if (!input) {
            return unexpected(input.error());
        }

        input->generation_sha256 = generation;
        auto settings = read_authoring(authoring);

        settings.inference.placed_sources = input->placed_sources;

        if (placed_lighting && !std::filesystem::exists(authoring)) {
            settings.lights.ceiling_limit = kPlacedCeilingLimit;
        }

        const auto result =
            interiors::infer(input->triangles, input->transitions, settings.inference);

        // Validate source selection before publishing any diagnostic or generated sidecar.
        warn_unreached_sources(result);
        const auto plan = owned ? source_plan(*input, settings, result) : std::string{};

        checked(write_interior_input(output / "interior-input.json", *input));
        checked(write_interior_report(
            output / "interior-inference.json", *input, settings.inference, result
        ));

        // Compare bytes, not timestamps: unchanged generated text can retain the earlier snapshot.
        bool changed = false;

        // Only a plan this tool owns is written.
        if (owned) {
            changed = publish_plan(sidecar, plan);
        }

        return changed;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}
}  // namespace openrac::lighting
