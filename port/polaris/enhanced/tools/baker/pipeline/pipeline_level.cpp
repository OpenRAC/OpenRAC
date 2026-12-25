// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One admitted export through native preparation, resumable transport and verified publication.

#include <chrono>
#include <sstream>
#include <stdexcept>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_lz4.h"
#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/tools/baker/batch_command.h"
#include "polaris/enhanced/tools/baker/output/original_texture_cache.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "polaris/enhanced/tools/baker/pipeline/pipeline_internal.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"

namespace openrac::lighting::pipeline {
namespace {
void pack_asset(const std::filesystem::path& path, std::size_t limit) {
    const auto bytes = read_bake_asset(path, limit);

    // A failed publication can leave already wrapped assets in the resumable work folder.
    if (is_lz4_bake_asset(bytes)) {
        return;
    }

    const auto frame = compress_bake_asset(bytes);

    // Assets that do not compress are left as they are.
    if (frame.empty()) {
        return;
    }

    // The native batch already verified the payload. Atomic publication checks the write and
    // close, and the LZ4 frame checksum protects the payload when it is read.
    const auto written =
        write_stage_file(path, {reinterpret_cast<const char*>(frame.data()), frame.size()});

    // A failed write is an error.
    if (!written) {
        throw std::runtime_error(written.error().message);
    }
}

void pack_level_assets(const std::filesystem::path& work, BakeThreadPool& pool) {
    const auto result = bake_json::document(work / "bake-result.json");
    std::vector<std::filesystem::path> small_grids;

    const auto pack_grid = [&](const std::filesystem::path& path) {
        // Large assets keep a single source and frame allocation per level controller.
        constexpr auto kParallelAssetLimit = static_cast<std::size_t>(8 * 1024 * 1024);

        // Large assets are packed on their own; small ones in the pool.
        if (std::filesystem::file_size(path) > kParallelAssetLimit) {
            pack_asset(path, kMaxProbeAssetBytes);
        } else {
            small_grids.push_back(path);
        }
    };
    pack_grid(work / "sparse.orpg");

    // Pack each region.
    for (const auto& region : result["regions"].items()) {
        pack_grid(work / region.string());
    }

    // Leave workers available for other levels' transport and bound simultaneous file buffers.
    parallel_bake_indices(small_grids.size(), {4, &pool}, [&](std::size_t index) {
        pack_asset(small_grids[index], kMaxProbeAssetBytes);
    });

    // Pack the environment when there is one.
    if (!result["environment"].is_null()) {
        pack_asset(work / "environment.orpe", kMaxEnvironmentAssetBytes);
    }
}

// Discards only mismatched cache-owned partials; matching completed grids retain native verification.
void prepare_work(
    const std::filesystem::path& cache,
    const std::filesystem::path& work,
    const json::Value& identity
) {
    bool same = false;

    // A malformed partial stamp invalidates reuse without trusting its unfinished grids.
    try {
        same = bake_json::equivalent(
            bake_json::document(work / "openrac-bake.partial.json"), identity
        );
    } catch (const std::exception&) {
        same = false;
    }

    // Only mismatched partial work is removed; verified matching grids are retained.
    if (std::filesystem::exists(work) && !same) {
        remove_cache_child(work, cache);
    }

    std::filesystem::create_directories(work);
    save(work / "openrac-bake.partial.json", identity);
}

// Borrowed per-level execution state, alive until all batch output work has finished.
struct LevelBakeExecution {
    const Options& options;      // Immutable coordinator options.
    BakeThreadPool& pool;        // Shared bounded compute workers.
    ProbeSourceHashes& sources;  // Content snapshots for this level only.
};

// Runs normal batch code directly; there are no native subprocesses or simulated input mailboxes.
int bake(
    const LevelBakeExecution& execution,
    const std::filesystem::path& level,
    const std::filesystem::path& work,
    std::ostream& output
) {
    const auto& options = execution.options;

    std::vector<std::string> arguments{
        "--level-dir",
        level.string(),
        "--batch-output",
        work.string(),
        "--automatic",
        "--resume",
        "--compression",
        probe_texture_token(options.texture_format),
        "--threads",
        std::to_string(options.threads),
        "--profiles-dir",
        options.profiles.string()
    };

    // Native transport and cache identity must share the explicit ray override.
    if (options.rays) {
        arguments.insert(arguments.end(), {"--rays", std::to_string(options.rays)});
    }

    // Zero bounces is a valid direct-only override.
    if (options.bounces >= 0) {
        arguments.insert(arguments.end(), {"--bounces", std::to_string(options.bounces)});
    }

    const auto overrides = level_overrides(options, level);
    const auto gameplay = bake_input(level / "bake-inputs/gameplay.bin", overrides);

    // Pass the overrides on.
    if (!overrides.empty()) {
        arguments.insert(arguments.end(), {"--level-overrides", overrides.string()});
    }

    const auto settings = region_settings(level, overrides);

    const bool analyse = settings["interior_lighting"].boolean() || settings["enabled"].boolean()
                         || profile(level, options).environment.uses_floor_placement();

    const auto manifest = bake_json::document(level / "manifest.json");

    // Background scenes declare no collision; missing declared floors must still fail preparation.
    if (analyse && !manifest["collision"].is_null() && std::filesystem::is_regular_file(gameplay)) {
        arguments.insert(arguments.end(), {"--prepare-interiors", gameplay.string()});
    }

    std::istringstream no_client;

    return run_batch_command(arguments, no_client, output, &execution.pool, &execution.sources);
}

// Empty transport scenes still need a verified result so subsequent update runs can retain them.
void empty_result(
    const Options& options, const std::filesystem::path& level, const std::filesystem::path& work
) {
    const auto resolved = parsed(describe_level_bake_profile(profile(level, options)));

    save(
        work / "bake-result.json",
        parsed(
            "{\"version\":1,\"verified\":true,\"empty\":true,\"note\":\"nothing to "
            "bake\",\"probe_format_version\":"
            + bake_json::json_text(resolved["probe_format_version"])
            + ",\"bake_version\":" + bake_json::json_text(resolved["bake_version"]) + "}"
        )
    );
}

// Where a level reports: the coordinator's events and the level's id.
struct LevelEvents {
    Events& events;  // The coordinator's event stream.
    unsigned id;     // The level's id in it.
};

void prepare_original_textures(
    LevelEvents report,
    const std::filesystem::path& level,
    const std::filesystem::path& output,
    BakeThreadPool& pool
) {
#if defined(__ANDROID__)
    try {
        report.events.line(report.id, "Bake stage: Compress original textures");
        report.events.line(report.id, bake_original_textures(level, output, pool));
    } catch (const std::exception& error) {
        // An optional texture cache must not prevent the lighting from being published.
        report.events.line(report.id, std::string("Original texture cache: ") + error.what());
    }
#else
    (void)report;
    (void)level;
    (void)output;
    (void)pool;
#endif
}

// Records a controller failure without publishing its partial lighting or stopping other levels.
void report_failure(
    LevelEvents report,
    const std::string& name,
    const std::exception& error,
    const std::filesystem::path& log,
    double elapsed_seconds
) {
    const auto detail = coordinator_string(error.what());

    report.events.line(
        report.id,
        "openrac-bake-error: {\"version\":1,\"code\":\"native\",\"title\":\"Lighting "
        "preparation failed\",\"detail\":"
            + detail
            + ",\"explanation\":\"The native pipeline could not complete this "
              "level.\",\"suggestion\":\"Check probe-bake.log and the retained batch.log, then "
              "retry.\",\"level\":"
            + coordinator_string(name) + ",\"log\":" + coordinator_string(log.string()) + '}'
    );
    report.events.finish(
        report.id,
        parsed(
            "{\"level\":" + coordinator_string(name) + ",\"verified\":false,\"elapsed_seconds\":"
            + std::to_string(elapsed_seconds) + ",\"error\":" + detail + '}'
        )
    );
}

// Records a verified level `label` after `elapsed_seconds`; `kept` is true when its cache was
// kept.
void report_verified(
    LevelEvents report,
    const std::string& label,
    bool kept,
    double elapsed_seconds,
    const std::string& variant
) {
    report.events.finish(
        report.id,
        parsed(
            "{\"level\":" + coordinator_string(label)
            + ",\"verified\":true,\"kept\":" + (kept ? "true" : "false")
            + (variant.empty() ? "" : ",\"variant\":" + coordinator_string(variant))
            + ",\"elapsed_seconds\":" + std::to_string(elapsed_seconds) + '}'
        )
    );
}

// Checks every packed file of the mod folder `overrides` has its prepared lighting inputs.
void require_prepared_inputs(const std::filesystem::path& overrides) {
    // A raw stack must be decoded by the editor before using its gameplay or geometry.
    for (const auto& file : std::filesystem::directory_iterator(overrides)) {
        const auto filename = file.path().filename().string();

        // Packed gameplay needs prepared gameplay.
        if (filename.starts_with("gameplay_") && file.path().extension() == ".wad"
            && !std::filesystem::is_regular_file(overrides / "bake-inputs/gameplay.bin")) {
            throw std::runtime_error("packed gameplay has no prepared lighting inputs");
        }

        // Packed geometry needs prepared collision.
        if ((filename.starts_with("core_") || filename.starts_with("data_")
             || filename.starts_with("index_"))
            && file.path().extension() == ".bin"
            && !std::filesystem::is_regular_file(overrides / "bake-inputs/collision.glb")) {
            throw std::runtime_error("packed collision has no prepared lighting inputs");
        }
    }
}

// The cache folder of a level: the output folder, or for the mod folder `overrides`, its variant
// folder inside it, made when missing.
std::filesystem::path level_cache(const Options& options, const std::filesystem::path& overrides) {
    auto cache = options.output;

    // Overrides must have prepared inputs for their packed files.
    if (!overrides.empty()) {
        require_prepared_inputs(overrides);
        cache /= std::filesystem::path("variants") / probe_variant_key(overrides);

        // The variant cache must stay inside its own path.
        if (std::filesystem::weakly_canonical(cache) != cache) {
            throw std::runtime_error("lighting variant cache redirects outside its own path");
        }

        std::filesystem::create_directories(cache);
    }

    return cache;
}

// Runs the native batch of `level` into `work`, its output going to the level's events. Returns
// the batch's status.
int bake_work(
    LevelEvents report,
    const LevelBakeExecution& execution,
    const std::filesystem::path& level,
    const std::filesystem::path& work
) {
    // Close all per-level streams before Windows directory publication.
    Output buffer(report.events, report.id, work);
    std::ostream output(&buffer);

    output.exceptions(std::ios::badbit | std::ios::failbit);
    const int status = bake(execution, level, work, output);

    buffer.finish();

    return status;
}

// Finishes the staged `work` after the batch's `status`: a sky-only level gets its empty result,
// others have their assets packed when asked. Throws when the batch failed.
void finish_work(
    LevelEvents report,
    const LevelBakeExecution& execution,
    const std::filesystem::path& level,
    const std::filesystem::path& work,
    int status
) {
    // Failed native verification leaves work staged and never publishes its result.
    if (status != 0 && status != 3) {
        throw std::runtime_error("native level bake failed; partial grids and batch.log retained");
    }

    // Sky-only levels still need a verified empty result for cache reuse.
    if (status == 3) {
        empty_result(execution.options, level, work);
    } else if (execution.options.lz4_assets) {
        report.events.line(report.id, "Bake stage: Compress exported assets");
        pack_level_assets(work, execution.pool);
    }
}
}  // namespace

void run_level(
    const Options& options, const Level& level, unsigned id, Events& events, BakeThreadPool& pool
) {
    const profiling::Zone timing("Automatic level pipeline");
    const auto started = std::chrono::steady_clock::now();

    const auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    };
    const auto name = level.path.filename().string();
    const LevelEvents report{events, id};

    // A level failure must preserve installed lighting and release admission for other levels.
    try {
        const auto overrides = level_overrides(options, level.path);
        const auto cache = level_cache(options, overrides);
        const auto final = cache / name;
        const auto variant = overrides.empty() ? std::string{} : cache.filename().string();

        events.line(id, "Bake stage: Prepare sources");
        prepare_sources(options, level.path, pool);
        recover(final);
        ProbeSourceHashes sources{probe_input_hash(level.path, overrides), {}};
        const auto identity = stamp(options, level.path, sources.initial);

        // Only a complete matching cache can bypass native transport verification.
        if (options.update && current(final, identity)) {
            if (overrides.empty()) {
                prepare_original_textures(report, level.path, final, pool);
            }

            report_verified(report, level.label, true, elapsed(), variant);
            return;
        }

        const auto work = cache / ('.' + name + ".partial");

        prepare_work(cache, work, identity);
        const LevelBakeExecution execution{options, pool, sources};

        finish_work(
            report, execution, level.path, work, bake_work(report, execution, level.path, work)
        );

        if (overrides.empty()) {
            prepare_original_textures(report, level.path, work, pool);
        }

        // Generated interiors may refresh source identity; commit only the final prepared snapshot.
        if (!overrides.empty() && cache.filename() != probe_variant_key(overrides)) {
            throw std::runtime_error("mod inputs changed during lighting preparation");
        }

        const auto completed = stamp(options, level.path, sources.verified);

        if (!bake_json::equivalent(
                identity["structure_hints_sha256"], completed["structure_hints_sha256"]
            )) {
            throw std::runtime_error("structure hints changed during lighting preparation");
        }

        save(work / "openrac-bake.json", completed);
        publish(work, final);
        std::filesystem::remove(final / "openrac-bake.partial.json");
        report_verified(report, level.label, false, elapsed(), variant);
    } catch (const std::exception& error) {
        report_failure(report, level.label, error, options.output / "probe-bake.log", elapsed());
    }
}
}  // namespace openrac::lighting::pipeline
