// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native source validation, declarative water decoding and shared emission preparation.

#include <chrono>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>

#include "common/profiler.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "polaris/enhanced/tools/baker/pipeline/pipeline_internal.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/sources/emission_prepare.h"
#include "polaris/enhanced/tools/water/water_bake.h"
#include "polaris/enhanced/tools/water/water_source.h"

namespace openrac::lighting::pipeline {
namespace {
// Owns a uniquely created water staging directory; cleanup never traverses unrelated children.
class WaterStage {
public:
    explicit WaterStage(const std::filesystem::path& level) {
        directory =
            level
            / (".water-native-"
               + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

        // Exclusive creation prevents one water writer from cleaning another writer staging files.
        if (!std::filesystem::create_directory(directory)) {
            throw std::runtime_error("cannot stage native water");
        }
    }

    ~WaterStage() {
        std::error_code ignored;

        // Cleanup touches only filenames owned by this staging object.
        for (const auto* name : {"input.json", "water.bin", "water.mesh"}) {
            std::filesystem::remove(directory / name, ignored);
        }

        std::filesystem::remove(directory, ignored);
    }

    WaterStage(const WaterStage&) = delete;
    WaterStage& operator=(const WaterStage&) = delete;
    WaterStage(WaterStage&&) = delete;
    WaterStage& operator=(WaterStage&&) = delete;
    std::filesystem::path directory;  // Exclusively owned, inside the source level.
};

// Verifies both members before deciding that an existing native water pair is reusable.
bool water_current(const std::filesystem::path& level, const json::Value& inputs) {
    // An incomplete water pair is a cache miss, never a trusted partial result.
    try {
        const auto stamp = bake_json::document(level / "water-bake.json");

        return stamp["version"].number() == 3 && bake_json::equivalent(stamp["inputs"], inputs)
               && stamp["outputs"][0].string() == bake_json::file_hash(level / "water.bin")
               && stamp["outputs"][1].string() == bake_json::file_hash(level / "water.mesh");
    } catch (const std::exception&) {
        return false;
    }
}

// Keeps the existing byte-for-byte water formats and fingerprints supplied by source decoding.
void prepare_water(const std::filesystem::path& level) {
    const profiling::Zone timing("Prepare native water");
    const auto boundaries = level / "water-boundaries.json";

    const auto inputs = parsed(
        "{\"algorithm\":\"native-water-sources-v1\",\"overlay\":"
        + coordinator_string(bake_json::file_hash(level / "bake-inputs/overlay.bin"))
        + ",\"profile\":" + coordinator_string(bake_json::file_hash(level / "probe-bake.json"))
        + ",\"collision\":" + coordinator_string(bake_json::file_hash(level / "collision.glb"))
        + ",\"boundaries\":"
        + (std::filesystem::is_regular_file(boundaries)
               ? coordinator_string(bake_json::file_hash(boundaries))
               : "null")
        + '}'
    );

    // Unchanged source identity and both output hashes avoid repeating numerical water work.
    if (water_current(level, inputs)) {
        return;
    }

    const auto decoded = water::decode_sources(level);

    // Bad source layouts cannot publish numerical outputs or a completed cache stamp.
    if (!decoded) {
        throw std::runtime_error(decoded.error().message);
    }

    const WaterStage stage(level);

    save(stage.directory / "input.json", *decoded);
    const auto result = water::bake(stage.directory / "input.json", stage.directory / "water.bin");

    // Failed water numerics cannot replace either published member.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    // The shared fingerprint protects consumers if publication is interrupted between files.
    for (const auto* name : {"water.bin", "water.mesh"}) {
        const auto replaced = replace_stage_file(stage.directory / name, level / name);

        // A failed replacement must not publish a completed water stamp.
        if (!replaced) {
            throw std::runtime_error(replaced.error().message);
        }
    }

    save(
        level / "water-bake.json",
        parsed(
            "{\"version\":3,\"inputs\":" + bake_json::json_text(inputs) + ",\"outputs\":[\""
            + bake_json::file_hash(level / "water.bin") + "\",\""
            + bake_json::file_hash(level / "water.mesh") + "\"]}"
        )
    );
}

// True when the published ocean response matches `sources` and its bytes still match its stamp.
bool ocean_current(const std::filesystem::path& level, const json::Value& sources) {
    // Reuse only a matching response whose bytes still match the published stamp.
    try {
        const auto stamp = bake_json::document(level / "ocean-bake.json");

        return stamp["version"].number() == 1 && bake_json::equivalent(stamp["inputs"], sources)
               && stamp["output"].string() == bake_json::file_hash(level / "ocean.wave");
    } catch (const std::exception&) {
        // A missing or damaged stamp or output needs a fresh response.
        return false;
    }
}

// Bake ocean transport only for an exported profile with a surveyed coast.
void prepare_ocean(const std::filesystem::path& level, const json::Value& coast) {
    const profiling::Zone timing("Prepare ocean response");
    const auto& origin = coast["origin"].items();

    // The coastal solver validates finite coordinates and depth.
    if (origin.size() != 2 || !origin[0].is_number() || !origin[1].is_number()) {
        throw std::runtime_error("expected two coordinates for the ocean coast origin");
    }

    const auto sources = parsed(
        "{\"coast\":" + bake_json::json_text(coast) + ",\"manifest\":"
        + coordinator_string(bake_json::file_hash(level / "manifest.json")) + ",\"placements\":"
        + coordinator_string(bake_json::file_hash(level / "placements.json")) + ",\"collision\":"
        + coordinator_string(bake_json::file_hash(level / "collision.glb")) + ",\"gameplay\":"
        + coordinator_string(bake_json::file_hash(level / "bake-inputs/gameplay.bin")) + '}'
    );

    // An up-to-date ocean is not baked again.
    if (ocean_current(level, sources)) {
        return;
    }

    constexpr unsigned kSide = 64;  // Runtime FFT tile width.
    constexpr double kCell = .5;    // Baked coastal cell spacing in world units.

    const auto patch =
        water::pokitaru_coast(level, {origin[0].number(), origin[1].number()}, kSide, kCell);

    // Incomplete retained level inputs cannot replace a published response.
    if (!patch) {
        throw std::runtime_error(patch.error().message);
    }

    const WaterStage stage(level);

    save(stage.directory / "input.json", parsed(*patch));
    const auto spectrum =
        water::ocean_spectrum(stage.directory / "input.json", coast["offshore_depth"].number());

    // A failed solve or write leaves the previous response intact.
    if (!spectrum) {
        throw std::runtime_error(spectrum.error().message);
    }

    const auto written = write_stage_file(level / "ocean.wave", *spectrum);

    // A failed write is an error.
    if (!written) {
        throw std::runtime_error(written.error().message);
    }

    save(
        level / "ocean-bake.json",
        parsed(
            "{\"version\":1,\"inputs\":" + bake_json::json_text(sources)
            + ",\"output\":" + coordinator_string(bake_json::file_hash(level / "ocean.wave")) + '}'
        )
    );
}

// Update only exported files still matching the last installed tracked profile.
void refresh_tracked_level_file(
    const std::filesystem::path& level,
    const std::filesystem::path& shipped,
    std::string_view ownership_name
) {
    const auto local = level / shipped.filename();
    const auto ownership = level / ownership_name;
    const bool has_local = std::filesystem::is_regular_file(local);
    const bool has_shipped = std::filesystem::is_regular_file(shipped);
    const bool has_ownership = std::filesystem::is_regular_file(ownership);

    // A missing tracked file may mean a standalone invocation without the shipped profiles.
    // A missing local file with an ownership record was removed by the user.
    if (!has_shipped || (!has_local && has_ownership)) {
        return;
    }

    const auto local_hash = has_local ? bake_json::file_hash(local) : std::string{};
    const auto shipped_hash = bake_json::file_hash(shipped);

    const auto recorded =
        has_ownership ? bake_json::source_bytes(ownership) : std::vector<std::uint8_t>{};
    const std::string last_installed(recorded.begin(), recorded.end());

    // No ownership record or a different digest means the export is locally authored.
    if (has_local && local_hash != shipped_hash && local_hash != last_installed) {
        return;
    }

    // Nothing to do when the local copy and the record match the shipped file.
    if (local_hash == shipped_hash && last_installed == shipped_hash) {
        return;
    }

    // Install the shipped file when the local one differs.
    if (local_hash != shipped_hash) {
        const auto bytes = bake_json::source_bytes(shipped);
        const auto installed = write_stage_file(local, std::string(bytes.begin(), bytes.end()));

        // A failed write is an error.
        if (!installed) {
            throw std::runtime_error(installed.error().message);
        }
    }

    const auto stamped = write_stage_file(ownership, shipped_hash);

    // A failed write is an error.
    if (!stamped) {
        throw std::runtime_error(stamped.error().message);
    }
}

// The reflection default a level's tracked profile ships.
struct ShippedDefault {
    json::Value document;       // The tracked probe-bake.json.
    bool unified = false;       // True for the authored volume list.
    const char* key = nullptr;  // "authored_volumes" or "global_probe".
    json::Value candidate;      // The default entry.
    bool has_default = false;   // True when there is a default and reflections are on.
};

// Reads the reflection default of the tracked profile at `shipped_path`.
ShippedDefault read_shipped_default(const std::filesystem::path& shipped_path) {
    ShippedDefault shipped;

    shipped.document = bake_json::document(shipped_path);
    const auto& settings = shipped.document["environment_probes"];

    shipped.unified = settings["authored_volumes"].is_array();
    shipped.key = shipped.unified ? "authored_volumes" : "global_probe";
    shipped.candidate = settings[shipped.key];
    // A list default needs an entry; a single global needs an object.
    shipped.has_default =
        (shipped.unified ? !shipped.candidate.items().empty() : shipped.candidate.is_object())
        && settings["enabled"].boolean(true);

    return shipped;
}

// The members of the level profile `local`'s environment_probes, empty when it has none; nothing
// when reflections are off or the entry is bad, which are left alone.
std::optional<bake_json::Object> local_environment(const bake_json::Object& local) {
    const auto found = local.find("environment_probes");
    bake_json::Object environment;

    // An existing entry may turn reflections off.
    if (found != local.end()) {
        const auto& current = found->second;

        // Reflections off, or a bad entry, are left alone.
        if (!current.is_object() || !current["enabled"].boolean(true)) {
            return std::nullopt;
        }

        environment = current.members();
    }

    return environment;
}

// What to do with a level's reflection default entry.
enum class DefaultAction {
    Leave,    // Keep the level's entry as it is.
    Record,   // Start tracking the entry, which already is the default.
    Replace,  // Replace the entry with the default.
};

// Decides what to do with the level's entry `current` of `environment` given the `shipped` default;
// `tracked` is true when `ownership` records the default last installed.
DefaultAction default_action(
    const ShippedDefault& shipped,
    bool tracked,
    const std::filesystem::path& ownership,
    const bake_json::Object& environment,
    bake_json::Object::const_iterator current
) {
    const bool matches_default = shipped.has_default && current != environment.end()
                                 && current->first == shipped.key
                                 && bake_json::equivalent(current->second, shipped.candidate);

    // A tracked entry is replaced only when it still matches the record.
    if (tracked) {
        // A user edit is kept.
        if (current == environment.end()
            || !bake_json::equivalent(current->second, bake_json::document(ownership, true))) {
            return DefaultAction::Leave;
        }

        // An entry that already matches is left.
        if (matches_default) {
            return DefaultAction::Leave;
        }

        return DefaultAction::Replace;
    }

    // Without an entry, only a default is added.
    if (current == environment.end()) {
        return shipped.has_default ? DefaultAction::Replace : DefaultAction::Leave;
    }

    // Older exports with the current default can start tracking it without a rebake.
    if (matches_default) {
        return DefaultAction::Record;
    }

    const auto& candidate = shipped.candidate;

    // An identical untracked legacy global can move to the new list.
    if (!(shipped.has_default && shipped.unified && current->first == "global_probe"
          && current->second.is_object() && candidate.items().size() == 1
          && candidate[0]["bounds"].string() == "level"
          && bake_json::equivalent(current->second["origin"], candidate[0]["origin"]))) {
        return DefaultAction::Leave;
    }

    return DefaultAction::Replace;
}

// Saves the `shipped` default as the level's profile `path` and records it in `ownership`, when
// there is a default the user does not own (`tracked` false).
void install_default(
    const ShippedDefault& shipped,
    bool tracked,
    const std::filesystem::path& path,
    const std::filesystem::path& ownership
) {
    // Only when there is a default the user does not own.
    if (shipped.has_default && !tracked) {
        save(path, shipped.document);
        save(ownership, shipped.candidate);
    }
}

// Compare only the installed field so edits to the rest of the exported profile stay independent.
void refresh_global_probe_default(
    const std::filesystem::path& level, const std::filesystem::path& shipped_path
) {
    // Without a shipped default there is nothing to refresh.
    if (!std::filesystem::is_regular_file(shipped_path)) {
        return;
    }

    const auto shipped = read_shipped_default(shipped_path);
    const auto path = level / "probe-bake.json";
    const auto ownership = level / ".global-reflection-probe";
    const bool tracked = std::filesystem::exists(ownership);

    // Without a local file, save the shipped default.
    if (!std::filesystem::exists(path)) {
        install_default(shipped, tracked, path, ownership);
        return;
    }

    auto local = bake_json::optional_object(path);
    auto environment = local_environment(local);

    // Reflections off, or a bad entry, are left alone.
    if (!environment) {
        return;
    }

    const auto current = environment->find(
        environment->contains("authored_volumes") ? "authored_volumes" : "global_probe"
    );
    const auto action = default_action(shipped, tracked, ownership, *environment, current);

    // Start tracking an entry that already is the default.
    if (action == DefaultAction::Record) {
        save(ownership, shipped.candidate);
    }

    // Only a replacement changes the profile.
    if (action != DefaultAction::Replace) {
        return;
    }

    // Remove the old entry.
    if (current != environment->end()) {
        environment->erase(current);
    }

    // Add the default when there is one.
    if (shipped.has_default) {
        (*environment)[shipped.key] = shipped.candidate;
    }

    local["environment_probes"] = bake_json::object_value(*environment);
    save(path, bake_json::object_value(local));

    // Record the default, or forget the record.
    if (shipped.has_default) {
        save(ownership, shipped.candidate);
    } else {
        std::filesystem::remove(ownership);
    }
}

// Upgrade exports that still have the exact defaults from before radial placement.
void refresh_radial_placement_default(
    const std::filesystem::path& level, const std::filesystem::path& shipped_path
) {
    const auto name = shipped_path.parent_path().filename();
    std::string previous;

    if (name == "level_22") {
        previous = R"({"version":1,"strategy":"scene"})";
    } else if (name == "level_23") {
        previous = R"({"version":1,"strategy":"scene","light_set":3})";
    } else if (name == "level_26") {
        previous = R"({"version":1,"light_set":2})";
    } else {
        return;
    }

    const auto path = level / "probe-bake.json";

    if (std::filesystem::is_regular_file(shipped_path)
        && (!std::filesystem::exists(path)
            || bake_json::equivalent(bake_json::document(path, true), parsed(previous)))) {
        save(path, bake_json::document(shipped_path));
    }
}

// Bakes the level's water when its export declares water tables, and its coast when its ocean
// profile surveys one.
void prepare_level_water(const std::filesystem::path& level, bool water) {
    // Only exports declaring water tables need the native water stage.
    if (water) {
        prepare_water(level);
    }

    const auto ocean = bake_json::optional_object(level / "ocean-profile.json");

    // Ocean optics alone do not opt a level into the coastal bake.
    if (const auto coast = ocean.find("coast"); coast != ocean.end() && !coast->second.is_null()) {
        prepare_ocean(level, coast->second);
    }
}

// Explicit opt-outs remove only generated interiors, preserving independent authored sources.
void remove_generated_interiors(
    const std::filesystem::path& level,
    const std::filesystem::path& overrides,
    const json::Value& settings
) {
    // Only generated interiors of an unmodded level that opts out are removed.
    if (overrides.empty() && !settings["interior_lighting"].boolean()
        && std::filesystem::exists(level / "probe-interiors.json")
        && bake_json::document(level / "probe-interiors.json")["generator"].string()
               == "openrac-interiors-v1") {
        std::filesystem::remove(level / "probe-interiors.json");
    }
}
}  // namespace

void prepare_sources(
    const Options& options, const std::filesystem::path& level, BakeThreadPool& pool
) {
    const profiling::Zone timing("Prepare exported bake sources");
    const auto manifest = bake_json::document(level / "manifest.json");
    const auto identity = manifest["game"].string() + '-' + manifest["version"].string();
    const auto directory = options.profiles / identity;
    const auto name = std::format("level_{:02}", static_cast<int>(manifest["level"].number()));
    const auto tracked_level = directory / name;
    const auto shared = identity == "rac2-pal" || identity == "rac2-ntsc2" ? "rac2-ntsc" : identity;
    const auto shared_directory = options.profiles / shared;

    const auto shipped_profile = shared_directory / name / "probe-bake.json";

    if (shared == "rac2-ntsc") {
        refresh_radial_placement_default(level, shipped_profile);
    }

    refresh_global_probe_default(level, shipped_profile);
    refresh_tracked_level_file(
        level, shared_directory / name / "directional-lighting.json", ".directional-lighting.sha256"
    );

    const auto profile = bake_json::optional_object(level / "probe-bake.json");
    const bool water = profile.contains("water_sources");

    // Exports declaring water must carry the matching tracked decoder profile.
    if (!manifest["bake_inputs"]["water"].is_null() && !water) {
        throw std::runtime_error("missing water_sources in probe-bake.json; re-export the level");
    }

    const auto overrides = level_overrides(options, level);
    const auto settings = region_settings(level, overrides);
    const auto environment = load_level_bake_profile(level, overrides).environment;

    const bool gameplay = settings["enabled"].boolean() || settings["interior_lighting"].boolean()
                          || environment.uses_floor_placement();

    // Current exports retain gameplay inputs; older exports must be regenerated.
    if (gameplay && !manifest["collision"].is_null()
        && !std::filesystem::is_regular_file(level / "bake-inputs/gameplay.bin")) {
        throw std::runtime_error(
            "missing bake-inputs/gameplay.bin; re-export the level before baking"
        );
    }

    prepare_level_water(level, water);
    refresh_tracked_level_file(
        level, tracked_level / "lighting-environments.json", ".lighting-environments.sha256"
    );
    refresh_tracked_level_file(
        level, tracked_level / "structure-hints.json", ".structure-hints.sha256"
    );
    const auto result = prepare_level_emission(
        level,
        shared_directory / "emission-materials.json",
        shared_directory / name / "probe-emission.json",
        {options.threads, &pool}
    );

    // Invalid material preparation cannot enter a verified scene snapshot.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    remove_generated_interiors(level, overrides, settings);
}
}  // namespace openrac::lighting::pipeline
