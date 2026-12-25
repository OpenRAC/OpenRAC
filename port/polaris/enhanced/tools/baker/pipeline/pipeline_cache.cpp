// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Semantic native cache identities and recoverable publication of complete verified level directories.

#include <stdexcept>
#include <utility>

#include "assets/disc/checksum.h"
#include "common/profiler.h"
#include "polaris/enhanced/lighting/probe_bricks.h"
#include "polaris/enhanced/tools/baker/output/gi_hint_report.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "polaris/enhanced/tools/baker/pipeline/pipeline_internal.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/planning/coverage_hints.h"
#include "polaris/enhanced/tools/baker/planning/structure_hints.h"
#include "polaris/enhanced/tools/baker/sources/emission_textures.h"
#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"
#include "polaris/enhanced/tools/baker/sources/interior_stage.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"

namespace openrac::lighting::pipeline {
json::Value parsed(const std::string& text) {
    json::Value result;
    std::string error;

    // Generated cache metadata must still parse as complete JSON.
    if (!json::parse(text, result, error)) {
        throw std::runtime_error("invalid pipeline JSON: " + error);
    }

    return result;
}

void save(const std::filesystem::path& path, const json::Value& value) {
    const auto result = write_stage_file(path, bake_json::json_text(value) + '\n');

    // An unclosed or unwritten stamp cannot authorise cache reuse.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

namespace {
// The resolved profile's description, as the launcher's existing profile digest reads it.
std::string profile_description(const LevelBakeProfile& resolved) {
    auto description = describe_level_bake_profile(resolved);

    // The launcher's existing profile digest excludes trailing command-line whitespace.
    while (!description.empty() && (description.back() == '\n' || description.back() == '\r')) {
        description.pop_back();
    }

    return description;
}

// True when `profile` authors a global reflection probe or reflection volumes.
bool authored_reflections(const json::Value& profile) {
    return profile["global_reflection_probe"].is_object()
           || !profile["authored_reflection_volumes"].items().empty();
}

// Adds the registered grid `names` to `assets`. False when a name escapes the cache directory.
bool add_registered_grids(const json::Value& names, std::vector<std::string>& assets) {
    // Every registered grid must be present before a level can be retained.
    for (const auto& value : names.items()) {
        const auto& name = value.string();

        // Registry names cannot escape their cache directory.
        if (name.empty() || std::filesystem::path(name).filename() != name
            || !name.ends_with(".orpg")) {
            return false;
        }

        assets.push_back(name);
    }

    return true;
}

// Adds the reflection asset to `assets` when the cache needs one or its `result` names one.
// `authored` is true for authored reflections. False when the result names another asset.
bool add_environment(
    const json::Value& identity,
    const json::Value& result,
    bool authored,
    std::vector<std::string>& assets
) {
    const bool needs_environment =
        authored
        || (identity["reflections"].boolean() && !result["environment_unavailable"].boolean());

    // Reflections need their asset.
    if (needs_environment || result.members().contains("environment")) {
        // It must be environment.orpe.
        if (result["environment"].string() != "environment.orpe") {
            return false;
        }

        assets.push_back("environment.orpe");
    }

    return true;
}

// True when every one of `assets` is a non-empty file in `output`.
bool assets_present(const std::filesystem::path& output, const std::vector<std::string>& assets) {
    // Missing or empty assets invalidate an otherwise matching stamp.
    for (const auto& name : assets) {
        // A verified flag cannot stand in for actual output bytes.
        if (!std::filesystem::is_regular_file(output / name)
            || !std::filesystem::file_size(output / name)) {
            return false;
        }
    }

    return true;
}

json::Value stamp_file_hash(const std::filesystem::path& path) {
    return parsed(coordinator_string(bake_json::file_hash(path)));
}

// Record optional inputs only when they contribute to the native bake.
void stamp_lighting_sources(
    bake_json::Object& fields,
    const std::filesystem::path& level,
    const std::filesystem::path& overrides,
    const std::filesystem::path& profiles
) {
    for (const auto& [key, path] : {
             std::pair{"lighting_environments_sha256", level / "lighting-environments.json"},
             std::pair{"cutscene_cameras_sha256", level / "bake-inputs/cutscene-cameras.json"},
         }) {
        if (std::filesystem::is_regular_file(path)) {
            fields.emplace(key, stamp_file_hash(path));
        }
    }

    const auto directional = level / "directional-lighting.json";

    if (directional_lighting_affects_bake(directional)) {
        fields.emplace("directional_lighting_sha256", stamp_file_hash(directional));
    }

    if (!overrides.empty()) {
        fields.emplace("modded", parsed("true"));
        const auto mod_directional = overrides / "directional-lighting.json";

        if (directional_lighting_affects_bake(mod_directional)) {
            fields.emplace("mod_directional_lighting_sha256", stamp_file_hash(mod_directional));
        }
    }

    if (directional_lighting_masks_base(level, overrides)) {
        fields.emplace("mod_directional_lighting_masks_base", parsed("true"));
    }

    if (const auto emission = emission_texture_fingerprint(level, profiles); !emission.empty()) {
        fields.emplace("emission_textures_sha256", parsed(coordinator_string(emission)));
    }

    if (const auto hints = structure_hints_hash(level); !hints.empty()) {
        fields.emplace("structure_hints_sha256", parsed(coordinator_string(hints)));
        fields.emplace(
            "structure_placement_version", parsed(std::to_string(kStructurePlacementVersion))
        );

        if (has_structure_render_picks(level)) {
            fields.emplace("structure_render_placement_version", parsed("2"));
        }
    }
}
}  // namespace

json::Value stamp(
    const Options& options, const std::filesystem::path& level, std::optional<std::uint64_t> source
) {
    const profiling::Zone timing("Compute native cache identity");
    const auto resolved = profile(level, options);
    const auto manifest = bake_json::document(level / "manifest.json");
    const auto whitelist = options.profiles / manifest["game"].string() / "moby-seeds.json";
    const auto overrides = level_overrides(options, level);
    const auto settings = region_settings(level, overrides);

    const auto moby_hash =
        (settings["enabled"].boolean() || resolved.environment.uses_floor_placement())
                && std::filesystem::is_regular_file(whitelist)
            ? coordinator_string(bake_json::file_hash(whitelist))
            : "null";
    const auto description = profile_description(resolved);
    assets::disc::Sha256 profile_digest;

    profile_digest.update(description);
    const auto profile_path = level / "probe-bake.json";

    bake_json::Object fields{
        {"version", parsed("5")},
        {"pipeline", parsed("1")},
        {"planner", parsed("6")},
        {"environment_algorithm", parsed("63")},
        {"source",
         parsed(coordinator_string(
             std::to_string(source ? *source : probe_input_hash(level, overrides))
         ))},
        {"manifest_sha256", stamp_file_hash(level / "manifest.json")},
        {"baker_profile_sha256",
         parsed(coordinator_string(assets::disc::to_hex(profile_digest.finish())))},
        {"profile_sha256",
         std::filesystem::is_regular_file(profile_path) ? stamp_file_hash(profile_path)
                                                        : json::Value{}},
        {"moby_whitelist_sha256", parsed(moby_hash)},
        {"profile", parsed(description)},
        {"regions", settings},
        {"interior", parsed(interior_stage_profile())},
        {"reflections", parsed(resolved.environment.enabled ? "true" : "false")},
    };

    // Changing the ceiling placement search changes the baked transport inputs.
    if (settings["interior_lighting"].boolean()
        || std::filesystem::is_regular_file(level / "probe-interiors.json")
        || !resolved.area_lights.empty()) {
        fields.emplace("ceiling_placement_revision", parsed("4"));
    }

    if (settings["interior_lighting"].boolean()
        && uses_placed_lighting(manifest["game"].string())) {
        fields.emplace("placed_lighting_revision", parsed(std::to_string(kPlacedLightingRevision)));
    }

    stamp_lighting_sources(fields, level, overrides, options.profiles);

    if (!settings["coverage_hints"].items().empty()) {
        fields.emplace("gi_hint_fit_version", parsed(std::to_string(kGiHintFitVersion)));
    }

    if (options.lz4_assets) {
        fields.emplace("asset_storage", parsed("\"lz4-v1\""));
    }

    return bake_json::object_value(fields);
}

void update_partial_sources(const std::filesystem::path& output, std::uint64_t source) {
    const auto path = output / "openrac-bake.partial.json";

    // Standalone automatic batches do not own the launcher's partial cache stamp.
    if (!std::filesystem::is_regular_file(path)) {
        return;
    }

    auto fields = bake_json::document(path).members();

    fields["source"] = parsed(coordinator_string(std::to_string(source)));
    save(path, bake_json::object_value(fields));
}

bool current(const std::filesystem::path& output, const json::Value& identity) {
    // Unreadable or incomplete caches are misses and retain their old files until replacement.
    try {
        // Runtime packages omit data needed by the authoring pipeline.
        if (std::filesystem::exists(output / kRuntimeBakeMarker)) {
            return false;
        }

        // Only an identical semantic identity can reuse verified lighting.
        if (!bake_json::equivalent(bake_json::document(output / "openrac-bake.json"), identity)) {
            return false;
        }

        const auto result = bake_json::document(output / "bake-result.json");

        // A retained partial result must never count as completed lighting.
        if (!result["verified"].boolean()) {
            return false;
        }

        const bool authored = authored_reflections(identity["profile"]);

        // A sky-only scene can skip lighting unless it explicitly requests a capture.
        if (result["empty"].boolean()) {
            return !authored;
        }

        const auto& names = result["regions"];

        // The registry must remain within the runtime local-volume limit.
        if (!names.is_array() || names.items().size() > 1024) {
            return false;
        }

        std::vector<std::string> assets{"sparse.orpg"};

        if (result["brick_lookup"].string() == kProbeBrickSidecar) {
            assets.emplace_back(kProbeBrickSidecar);
        } else if (result["brick_lookup"].string() == kStandaloneProbeBricks) {
            assets.emplace_back(kStandaloneProbeBricks);
        }

        // Coverage hints add their report.
        if (!identity["regions"]["coverage_hints"].items().empty()) {
            assets.push_back(kGiHintReportName);
        }

        // A structure report is an asset when written.
        if (result["structure_placement"].string() == kStructurePlacementReport) {
            assets.push_back(kStructurePlacementReport);
        }

        // Grid names and the reflection asset must be valid.
        if (!add_registered_grids(names, assets)
            || !add_environment(identity, result, authored, assets)) {
            return false;
        }

        return assets_present(output, assets);
    } catch (const std::exception&) {
        return false;
    }
}

void remove_cache_child(const std::filesystem::path& child, const std::filesystem::path& root) {
    const auto resolved = std::filesystem::weakly_canonical(child);
    const auto parent = std::filesystem::canonical(root);

    // Recursive cleanup is limited to an immediate cache child, after resolving symlinks.
    if (resolved.parent_path() != parent || resolved == parent) {
        throw std::runtime_error("refusing cleanup outside the bake cache");
    }

    std::filesystem::remove_all(resolved);
}

namespace {
// Requires the shared atomic move policy before advancing a publication transaction.
void rename_directory(const std::filesystem::path& source, const std::filesystem::path& target) {
    const auto result = rename_stage_file(source, target);

    // A persistent lock leaves the original transaction state available for rollback or retry.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}
}  // namespace

void recover(const std::filesystem::path& final) {
    const auto root = std::filesystem::canonical(final.parent_path());
    const auto previous = root / ('.' + final.filename().string() + ".previous");

    // Recovery may move or remove only an immediate resolved cache child.
    if (std::filesystem::exists(previous)) {
        // Recovery must never move a symlinked backup outside cache ownership.
        if (std::filesystem::weakly_canonical(previous).parent_path() != root) {
            throw std::runtime_error("previous cache directory escapes the cache root");
        }

        // A retained previous directory restores an installation interrupted between renames.
        if (!std::filesystem::exists(final)) {
            rename_directory(previous, final);
        } else {
            remove_cache_child(previous, root);
        }
    }
}

void publish(const std::filesystem::path& work, const std::filesystem::path& final) {
    const profiling::Zone timing("Install verified lighting");
    const auto root = std::filesystem::canonical(final.parent_path());
    const auto previous = root / ('.' + final.filename().string() + ".previous");

    recover(final);

    // Every rename endpoint is resolved inside the same cache before moving any published data.
    if (std::filesystem::weakly_canonical(work).parent_path() != root
        || std::filesystem::weakly_canonical(final).parent_path() != root) {
        throw std::runtime_error("publication paths escape the bake cache");
    }

    const bool moved = std::filesystem::exists(final);

    // The old installation is retained until its replacement is installed.
    if (moved) {
        rename_directory(final, previous);
    }

    // A failed directory swap must preserve the previous published lighting.
    try {
        rename_directory(work, final);
    } catch (const std::exception& error) {
        // Rollback is necessary only after the old directory has moved.
        if (moved) {
            const auto rollback = rename_stage_file(previous, final);

            // A failed restoration reports the retained backup location instead of deleting it.
            if (!rollback) {
                throw std::runtime_error(
                    "installation failed; previous lighting retained at " + previous.string() + ": "
                    + error.what() + "; restoration failed: " + rollback.error().message
                );
            }
        }

        throw;
    }

    // Keep a harmless backup if cleanup is denied after successful installation.
    if (moved) {
        std::error_code ignored;

        std::filesystem::remove_all(previous, ignored);
    }
}
}  // namespace openrac::lighting::pipeline
