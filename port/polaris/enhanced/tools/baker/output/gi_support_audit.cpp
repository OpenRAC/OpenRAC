// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Read-only CPU reference sampling of the actual registered GPU probe payloads.

#include "polaris/enhanced/tools/baker/output/gi_support_audit.h"

#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/environment_gi.h"
#include "polaris/enhanced/tools/baker/output/probe_output.h"
#include "polaris/enhanced/tools/baker/output/probe_packaging.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"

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

// Names of the four support kinds, in the order of their counts.
constexpr std::array<const char*, 4> kSupportLabels{"missing", "sparse", "dense", "mixed"};

// Validates receiver count and identity before sampling the registered field.
void check_receivers(const json::Value& result, const json::Value& request) {
    if (request["version"].number() != 1 || !request["receivers"].is_array()
        || request["receivers"].items().empty() || request["receivers"].items().size() > 16384
        || request["game_version"].string() != result["game_version"].string()
        || request["level"].number(-1) != result["level"].number(-2)) {
        throw std::runtime_error(
            "GI audit needs 1..16384 receivers matching the registered game and level"
        );
    }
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

std::array<Float3, 5> receiver_views(Float3 n) {
    using namespace bake_detail;
    const auto tangent = unit(cross(n, std::abs(n[2]) < .9f ? Float3{0, 0, 1} : Float3{0, 1, 0}));
    const auto bitangent = cross(n, tangent);

    return {
        n,
        unit(add(n, tangent)),
        unit(add(n, mul(tangent, -1))),
        unit(add(n, bitangent)),
        unit(add(n, mul(bitangent, -1)))
    };
}

// Writes receiver number `index` and its five sampled views to `samples`.
void write_receiver(
    std::ostream& samples, const json::Value& receiver, unsigned index, const AuditSampling& audit
) {
    const auto p = point(receiver["position"]);
    const auto n = bake_detail::unit(point(receiver["normal"]));
    const auto views = receiver_views(n);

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
    const bool standalone = result["brick_lookup"].string() == kStandaloneProbeBricks;

    if (!standalone && fs::is_regular_file(root / "runtime-bake.json")
        && !result["brick_lookup"].is_null()) {
        throw std::runtime_error(
            "GI audit cannot sample the packaged brick lookup; use the full authoring bake "
            "for a regional GI audit"
        );
    }

    verify_probe_registry(root, result);
    const auto request = bake_json::document(receivers);

    check_receivers(result, request);
    EnvironmentBakeSettings options;

    options.normal_bias = bias(request, "normal_bias");
    options.view_bias = bias(request, "view_bias");
    const auto volumes = load_registered_probes(registered_probe_files(root, result), result);

    if (volumes.size() != 1) {
        throw std::runtime_error("GI audit requires a free-probe bake; prepare lighting again");
    }

    std::optional<FreeProbeField> free_field;

    if (standalone) {
        free_field = read_free_probe_field(root);
    }

    const bake_detail::CaptureGi field(
        volumes,
        free_field ? &free_field->lookup : nullptr,
        free_field ? &free_field->captures : nullptr
    );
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
