// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Read-only CPU reference sampling of the actual registered GPU probe payloads.

#include "enhanced/tools/baker/output/gi_support_audit.h"

#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

#include "enhanced/lighting/environment_gi.h"
#include "enhanced/lighting/probe_density.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"

namespace openrac::lighting {
namespace {
namespace fs = std::filesystem;

// Bound receiver vectors before bin indexing or normalisation.
Float3 point(const json::Value& value) {
    // A vector has three numbers.
    if (!value.is_array() || value.items().size() != 3) {
        throw std::runtime_error("GI receiver vectors require three finite numbers");
    }

    Float3 result{};

    // Each must be finite and within 10 million units.
    for (unsigned a = 0; a < 3; ++a) {
        result[a] = static_cast<float>(value[a].number());

        // A bad component is an error.
        if (!value[a].is_number() || !std::isfinite(result[a]) || std::abs(result[a]) > 1e7f) {
            throw std::runtime_error("GI receiver coordinate exceeds supported limits");
        }
    }

    return result;
}

// Use the shared reference defaults unless the audit explicitly matches another runtime setting.
float bias(const json::Value& request, const char* key) {
    // Without a bias the default is half a unit.
    if (request[key].is_null()) {
        return .5f;
    }

    const auto value = request[key].number(-1);

    // The bias is from 0 to 16 units.
    if (!std::isfinite(value) || value < 0 || value > 16) {
        throw std::runtime_error("GI audit bias must be between zero and sixteen world units");
    }

    return static_cast<float>(value);
}

// Preserve round-trip component precision selected by the enclosing report stream.
void vector_json(std::ostream& out, Float3 p) {
    out << '[' << p[0] << ',' << p[1] << ',' << p[2] << ']';
}

// Reject aliases and paths outside the selected bake before decoding owned asset bytes.
fs::path asset(const fs::path& root, const std::string& name) {
    const fs::path relative(name);

    // A plain .orpg file name only.
    if (name.empty() || name.find_first_of("/\\:") != std::string::npos
        || relative.extension() != ".orpg" || relative != relative.filename()) {
        throw std::runtime_error("invalid registered GI asset name");
    }

    const auto path = fs::canonical(root / relative);

    // The file must stay inside the bake folder.
    if (path.parent_path() != root) {
        throw std::runtime_error("registered GI asset escapes bake directory");
    }

    return path;
}

// Names of the four support kinds, in the order of their counts.
constexpr std::array<const char*, 4> kSupportLabels{"missing", "sparse", "dense", "mixed"};

// Checks that the bake's registration is verified and matches `registry`, and that `request`
// names 1 to 16384 receivers of the registered game and level; throws when not.
void check_audit_inputs(
    const json::Value& result, const json::Value& registry, const json::Value& request
) {
    // The registration must be verified and match the registry.
    if (result["version"].number() != 1 || !result["verified"].boolean()
        || !result["regions"].is_array() || result["regions"].items().size() > 1024
        || !bake_json::equivalent(result["regions"], registry["regions"])) {
        throw std::runtime_error("GI audit requires consistent verified final registration");
    }

    // 1 to 16384 receivers for the registered game and level.
    if (request["version"].number() != 1 || !request["receivers"].is_array()
        || request["receivers"].items().empty() || request["receivers"].items().size() > 16384
        || request["game_version"].string() != result["game_version"].string()
        || request["level"].number(-1) != result["level"].number(-2)) {
        throw std::runtime_error(
            "GI audit needs 1..16384 receivers matching the registered game and level"
        );
    }
}

// Decodes the registered sparse field and dense regions of the bake in `root`, sparse first.
std::vector<ProbeVolume> load_registered_volumes(const fs::path& root, const json::Value& result) {
    std::vector<ProbeVolume> volumes;
    std::set<fs::path> seen;

    // Expand quantized payloads exactly as offline reflection and density validation do.
    auto load = [&](const std::string& name) {
        const auto path = asset(root, name);

        // Each asset is loaded once.
        if (!seen.insert(path).second) {
            throw std::runtime_error("duplicate registered GI asset");
        }

        volumes.push_back(decode_probes(bake_json::source_bytes(path)));
        const auto& grid = volumes.back().grid;

        // Every grid must match the bake's identity.
        if (grid.game_version != result["game_version"].string()
            || grid.level != result["level"].number(-1)
            || grid.scene_hash != volumes.front().grid.scene_hash
            || std::to_string(grid.scene_hash) != result["scene_hash"].string()) {
            throw std::runtime_error("registered GI grid identity disagrees with bake");
        }
    };

    // The sparse field must be registered.
    if (result["sparse"].string() != "sparse.orpg") {
        throw std::runtime_error("GI audit requires the registered sparse field");
    }

    load("sparse.orpg");

    // Load each dense region.
    for (const auto& name : result["regions"].items()) {
        // Each must be a region file name.
        if (!name.is_string() || !name.string().starts_with("region-")) {
            throw std::runtime_error("invalid dense GI registration");
        }

        load(name.string());
    }

    return volumes;
}

// Returns the index in `kSupportLabels` of a view's support: missing when not `sampled`, else
// sparse, dense or mixed by the weights in `support`.
unsigned support_kind(bool sampled, const ProbeRegionSupport& support) {
    // An unsampled view is missing.
    if (!sampled) {
        return 0;
    }

    // Without dense weight the view is sparse.
    if (support.dense <= 0) {
        return 1;
    }

    // Without sparse weight it is dense, otherwise mixed.
    if (support.sparse <= 0) {
        return 2;
    }

    return 3;
}

// The field, settings and counts every receiver of one audit shares.
struct AuditSampling {
    const bake_detail::CaptureGi& field;     // The registered volumes.
    const EnvironmentBakeSettings& options;  // The receiver biases.
    std::array<std::size_t, 4>& counts;      // Views per support kind, added to.
};

// Writes receiver number `index` and its five sampled views to `samples`.
void write_receiver(
    std::ostream& samples, const json::Value& receiver, unsigned index, const AuditSampling& audit
) {
    const auto p = point(receiver["position"]);
    const auto n = bake_detail::unit(point(receiver["normal"]));
    const auto views = bake_detail::probe_density_views(n);

    samples << (index ? ",{" : "{") << "\"index\":" << index << ",\"position\":";
    vector_json(samples, p);
    samples << ",\"normal\":";
    vector_json(samples, n);
    samples << ",\"views\":[";

    // Sample each view.
    for (unsigned v = 0; v < views.size(); ++v) {
        ProbeRegionSupport support;
        const auto sample = audit.field.sample_result(p, n, views[v], audit.options, &support);

        const unsigned kind = support_kind(sample.has_value(), support);

        ++audit.counts[kind];
        samples << (v ? ",{" : "{") << "\"support\":\"" << kSupportLabels[kind]
                << "\",\"dense_weight\":" << support.dense
                << ",\"sparse_weight\":" << support.sparse << ",\"irradiance\":";
        vector_json(samples, sample ? sample->irradiance : Float3{});
        samples << ",\"confidence\":" << (sample ? sample->confidence : 0)
                << ",\"coverage\":" << (sample ? sample->coverage : 0) << '}';
    }

    samples << "]}";
}
}  // namespace

// Complete all decoding and sampling before exposing any report bytes to the CLI.
std::string audit_gi_support(const fs::path& directory, const fs::path& receivers) {
    const auto root = fs::canonical(directory);
    const auto result = bake_json::document(root / "bake-result.json");
    const auto registry = bake_json::document(root / "sparse.orpg.regions.json");
    const auto request = bake_json::document(receivers);

    check_audit_inputs(result, registry, request);
    EnvironmentBakeSettings options;

    options.normal_bias = bias(request, "normal_bias");
    options.view_bias = bias(request, "view_bias");
    const auto volumes = load_registered_volumes(root, result);

    const bake_detail::CaptureGi field(volumes);
    std::array<std::size_t, 4> counts{};
    const AuditSampling audit{field, options, counts};
    std::ostringstream samples;

    samples << std::setprecision(std::numeric_limits<float>::max_digits10) << '[';
    unsigned index = 0;

    // Stable request/view order makes repeated reports directly comparable.
    for (const auto& receiver : request["receivers"].items()) {
        write_receiver(samples, receiver, index++, audit);
    }

    samples << ']';
    // Counts describe only the supplied receiver domain, not complete scene coverage.
    std::ostringstream out;

    out << std::setprecision(std::numeric_limits<float>::max_digits10)
        << "{\"version\":1,\"method\":\"cpu_capture_gi\",\"camera_culling\":false"
        << ",\"game_version\":" << bake_json::json_text(result["game_version"])
        << ",\"level\":" << volumes.front().grid.level << ",\"scene_hash\":\""
        << volumes.front().grid.scene_hash << '"' << ",\"receiver_sha256\":\""
        << bake_json::file_hash(receivers) << '"'
        << ",\"receiver_selection\":" << bake_json::json_text(request["selection"])
        << ",\"normal_bias\":" << options.normal_bias << ",\"view_bias\":" << options.view_bias
        << ",\"dense_grids\":" << volumes.size() - 1 << ",\"receiver_count\":" << index
        << ",\"views_per_receiver\":5,\"counts\":{";

    // Write each count.
    for (unsigned i = 0; i < counts.size(); ++i) {
        out << (i ? ",\"" : "\"") << kSupportLabels[i] << "\":" << counts[i];
    }

    out << "},\"samples\":" << samples.str() << "}\n";

    return out.str();
}
}  // namespace openrac::lighting
