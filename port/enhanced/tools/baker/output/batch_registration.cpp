// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Fixed asset names after verified output and source checks.

#include "enhanced/tools/baker/output/batch_registration.h"

#include <format>
#include <stdexcept>

#include "common/profiler.h"
#include "enhanced/tools/baker/batch.h"
#include "enhanced/tools/baker/output/gi_hint_report.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
namespace {
// Rejects a missing or empty native output before any verified registration is published.
void require_asset(const std::filesystem::path& path) {
    // Tracing completion alone is insufficient if the expected file was never written.
    if (!std::filesystem::is_regular_file(path) || std::filesystem::file_size(path) == 0) {
        throw std::runtime_error("baker output is missing or empty: " + path.string());
    }
}

// Checks every fixed grid name while constructing the runtime region registry.
std::string region_registry(const std::filesystem::path& directory, std::size_t count) {
    require_asset(directory / "sparse.orpg");
    std::string regions = "[";

    // Final plan order fixes registry order independently of worker completion.
    for (std::size_t index = 0; index < count; ++index) {
        const auto name = std::format("region-{:03}.orpg", index);

        require_asset(directory / name);

        // JSON separators belong between fixed filenames only.
        if (index) {
            regions += ',';
        }

        regions += coordinator_string(name);
    }

    return regions + ']';
}

// Stages each complete report before replacing its existing resume copy.
void publish(const std::filesystem::path& path, const std::string& text) {
    const auto result = write_stage_file(path, text + '\n');

    // Registration failures must propagate instead of emitting the completion marker.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

// Registers only native-verified assets; the result marker is written after both registries.
void register_outputs(
    const ProbeBatchOptions& options, const json::Value& plan, const ProbeBatchResult& batch
) {
    const auto regions = region_registry(options.output_directory, batch.dense_regions);
    const auto& report = plan["registration"];
    const auto& profile = report["bake_profile"];

    std::string text =
        "{\"version\":1,\"game_version\":" + bake_json::json_text(plan["coarse"]["game_version"])
        + ",\"level\":" + bake_json::json_text(plan["coarse"]["level"])
        + ",\"scene_hash\":" + bake_json::json_text(plan["scene_hash"])
        + ",\"sparse\":\"sparse.orpg\",\"regions\":" + regions
        + ",\"probe_format_version\":" + bake_json::json_text(profile["probe_format_version"])
        + ",\"bake_version\":" + bake_json::json_text(profile["bake_version"])
        + ",\"verified\":true,\"emission\":" + bake_json::json_text(report["emission"]);

    // Adaptive validation publishes a report only when requested for this completed run.
    if (std::filesystem::is_regular_file(options.output_directory / "probe-density-report.json")) {
        text += ",\"density_report\":\"probe-density-report.json\"";
    }

    // Coverage hints register their report.
    if (!plan["coverage_hints"].items().empty()) {
        require_asset(options.output_directory / kGiHintReportName);
        text += ",\"gi_hint_report\":" + coordinator_string(kGiHintReportName);
    }

    // A written structure report is registered.
    if (std::filesystem::is_regular_file(options.output_directory / kStructurePlacementReport)) {
        text += ",\"structure_placement\":" + coordinator_string(kStructurePlacementReport);
    }

    // Optional reflection captures are registered only after their stage completed.
    if (batch.environment_unavailable) {
        text += ",\"environment_unavailable\":true";
    } else if (std::filesystem::is_regular_file(options.output_directory / "environment.orpe")) {
        text += ",\"environment\":\"environment.orpe\"";
    }

    const std::string registry = "{\"regions\":" + regions + '}';

    publish(options.output_directory / "sparse.orpg.regions.json", registry);
    publish(options.output_directory / "regions.json", registry);
    publish(options.output_directory / "bake-result.json", text + '}');
}
}  // namespace

Result<void> register_batch_outputs(
    const ProbeBatchOptions& options, const ProbeBatchResult& batch
) {
    // Filesystem errors leave the batch incomplete, retaining partial data for diagnosis.
    try {
        const profiling::Zone timing("Register verified bake outputs");
        json::Value plan;
        std::string error;

        // Registration metadata must come from the same accepted native final plan.
        if (!json::parse(options.plan, plan, error) || !plan["registration"].is_object()) {
            throw std::runtime_error("missing native bake registration metadata");
        }

        register_outputs(options, plan, batch);
        return {};
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}
}  // namespace openrac::lighting
