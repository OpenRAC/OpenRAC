// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bake the level-wide sparse fallback, free captures, then reflection probes.

#include "polaris/enhanced/tools/baker/batch.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/probe_texture_encode.h"
#include "polaris/enhanced/tools/baker/output/environment_stage.h"
#include "polaris/enhanced/tools/baker/output/gi_hint_report.h"
#include "polaris/enhanced/tools/baker/output/probe_output.h"
#include "polaris/enhanced/tools/baker/output/probe_packaging.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/output/structure_placement_report.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/planning/batch_grids.h"
#include "polaris/enhanced/tools/baker/probe_rounding.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"

namespace fs = std::filesystem;

namespace openrac::lighting {
namespace {
std::optional<std::vector<std::uint8_t>> finished_bytes(const BatchJob& job) {
    const profiling::Zone timing("Read cached probe asset");

    // A cached asset needs its file and its report.
    if (!fs::exists(job.path) || !fs::exists(job.path.string() + ".txt")) {
        return std::nullopt;
    }

    std::ifstream input(job.path, std::ios::binary);

    std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>()
    );

    // A failed read means no cached bytes.
    if (!input.good() && !input.eof()) {
        return std::nullopt;
    }

    return bytes;
}

// Read the actual file back and verify exactly the bytes produced by this grid.
ProbeVolume verify_batch_file(const BatchJob& job, const std::vector<std::uint8_t>& encoded) {
    auto checked = verify_probe_file(job.path, job.grid, encoded);

    // A file that does not verify is an error.
    if (!checked) {
        throw std::runtime_error(checked.error().message);
    }

    return std::move(*checked);
}

// The storage formats `grid` is planned with under `settings`, in an otherwise empty volume.
ProbeVolume planned_storage(const ProbeGrid& grid, const BakeSettings& settings) {
    ProbeVolume volume;

    volume.grid = grid;

    // A full-resolution grid uses the chosen colour format and RG16 depth.
    if (grid.map_resolution == 6) {
        volume.colour_format = settings.texture_format;
        volume.depth_format = ProbeDepthFormat::Rg16;
    }

    return volume;
}

// Throws `message` when the level's sources no longer match the snapshot the batch planned from.
void require_unchanged_sources(
    const scene::LevelData& level,
    const ProbeBatchOptions& options,
    const StructurePlan& structures,
    const char* message
) {
    // The level must not change while the batch runs.
    if (probe_input_hash(level.dir, level.overrides) != options.source_snapshot
        || structure_hints_hash(level.dir) != structures.source_sha256) {
        throw std::runtime_error(message);
    }
}

// Progress over the whole level, in probes: every grid's, the ones kept counted as done.
struct BatchProgress {
    std::ostream& output;   // Where the progress lines go.
    std::size_t total = 0;  // Probes of every grid.
    std::size_t shown = 0;  // Probes in the last progress line.
    std::string_view label = "Probes ";
};

// Prints `now` probes done when it moved far enough since the last line.
void report_done(BatchProgress& progress, std::size_t now) {
    // Each half per cent at most: a level has up to a few million probes.
    if (progress.total > 0
        && (now == progress.total || (now - progress.shown) * 200 >= progress.total)) {
        progress.output << progress.label << now << '/' << progress.total << '\n' << std::flush;
        progress.shown = now;
    }
}

bool resume_sparse(const BatchJob& job, const BakeSettings& settings, std::ostream& output) {
    if (const auto bytes = finished_bytes(job)) {
        try {
            const RuntimeProbeRounding rounding;
            const auto stored = decode_gpu_probes(*bytes);
            const auto expected = planned_storage(job.grid, settings);

            if (stored.colour_format != expected.colour_format
                || stored.depth_format != expected.depth_format) {
                throw std::runtime_error("kept probe grid has another compression format");
            }

            const auto checked = verify_batch_file(job, *bytes);

            if (checked.grid.settings_hash != probe_bake_settings_hash(checked.grid, settings)) {
                throw std::runtime_error("kept probe grid has other settings");
            }

            output << "Kept sparse.orpg\nVerified sparse.orpg\n";
            return true;
        } catch (const std::exception& error) {
            output << "Lighting warning: rebuilding rejected cached grid sparse.orpg: "
                   << error.what() << '\n';
        }
    }

    fs::remove(job.path);
    fs::remove(job.path.string() + ".txt");

    return false;
}

void bake_sparse(
    const scene::LevelData& level,
    const BakeSceneExport& exported,
    const BatchJob& job,
    const ProbeBatchOptions& options,
    BakeThreadPool& workers,
    bake_detail::EmissionAverageCache& emission_cache,
    std::unique_ptr<ProbeBaker>& baker,
    std::ostream& output
) {
    BatchProgress progress{output, job.grid.probe_count()};

    output << "Probe batch probes " << progress.total << '\n' << std::flush;

    if (options.resume && resume_sparse(job, options.settings, output)) {
        report_done(progress, progress.total);
        return;
    }

    output << "Baking sparse.orpg\n" << std::flush;
    const auto started = std::chrono::steady_clock::now();

    baker = std::make_unique<ProbeBaker>(
        exported.scene, options.settings, options.threads, &workers, &emission_cache
    );
    auto volume = baker->bake(
        job.grid,
        [&](std::size_t baked, std::size_t) { report_done(progress, baked); },
        options.threads
    );
    report_done(progress, progress.total);

    if (volume.grid.settings_hash != probe_bake_settings_hash(volume.grid, options.settings)) {
        throw std::runtime_error("sparse probe payload has stale grid settings");
    }

    const ProbeBakeReport descriptions(level, exported, options.settings, options.light_set);

    auto bytes =
        encode_baked_probes(volume, options.settings.texture_format, {options.threads, &workers});
    const auto valid =
        std::ranges::count_if(volume.probes, [](const Probe& probe) { return probe.valid; });
    const auto relocated =
        std::ranges::count_if(volume.probes, [](const Probe& probe) { return probe.relocated; });
    const ProbeFileOutput file{
        job.path,
        volume.grid,
        std::move(bytes),
        descriptions.describe(volume.grid),
        {volume.probes.size(),
         static_cast<std::size_t>(valid),
         static_cast<std::size_t>(relocated)},
        started
    };
    volume = {};
    const auto completed = write_probe_output(file, {level, options.settings});

    if (!completed) {
        throw std::runtime_error(completed.error().message);
    }

    output << *completed << std::flush;
}
}  // namespace

ProbeBatchResult run_probe_batch(
    const scene::LevelData& level,
    const BakeSceneExport& exported,
    const ProbeGrid& sparse_grid,
    const ProbeBatchOptions& options,
    bake_detail::EmissionAverageCache& emission_cache,
    std::ostream& output
) {
    const profiling::Zone trace("Bake level batch");
    std::unique_ptr<BakeThreadPool> local_workers;

    if (!options.pool) {
        local_workers = std::make_unique<BakeThreadPool>(options.threads);
    }

    auto& workers = options.pool ? *options.pool : *local_workers;

    const auto plan =
        plan_batch_grids(exported, sparse_grid, options, {options.threads, &workers}, output);

    require_unchanged_sources(
        level, options, plan.structures, "source level changed during planning; no batch started"
    );

    for (const auto& name :
         {std::string(kStandaloneProbeBricks),
          std::string("environment.orpe"),
          std::string("environment.orpe.tmp")}) {
        const auto path = options.output_directory / name;

        if (!fs::exists(path)) {
            continue;
        }

        if (!options.resume) {
            throw std::runtime_error("probe batch output already exists");
        }

        fs::remove(path);
    }

    std::unique_ptr<ProbeBaker> baker;

    bake_sparse(level, exported, plan.sparse, options, workers, emission_cache, baker, output);

    // An authored render pick needs a separate export with primitive ranges.
    if (has_structure_render_picks(level.dir)) {
        baker.reset();
    }

    const auto stamp_path = options.output_directory / "openrac-bake.partial.json";

    const auto stamp =
        fs::is_regular_file(stamp_path) ? bake_json::document(stamp_path) : json::Value{};
    output << "Bake stage: Place free probes\n";
    BatchProgress free_progress{output, 0, 0, "Free probes "};

    output << bake_automatic_bricks(
        {options,
         exported,
         baker.get(),
         plan,
         [&](std::size_t done, std::size_t total) {
             free_progress.total = total;

             if (!done) {
                 output << "Free probes 0/" << total << '\n' << std::flush;
             } else {
                 report_done(free_progress, done);
             }
         }},
        stamp["asset_storage"].string() == "lz4-v1",
        {options.threads, &workers},
        plan.authored_positions,
        plan.authored_surfaces
    );
    baker.reset();
    FreeProbeField field;

    if ((!plan.hints.empty() || !plan.structures.receivers.empty())
        && fs::is_regular_file(options.output_directory / kStandaloneProbeBricks)) {
        field = read_free_probe_field(options.output_directory);
    }

    report_gi_hints(options.output_directory, plan.hints, output, field);
    report_structure_bake(options.output_directory, plan.structures, output, field);

    const bool environment_unavailable = bake_level_environment(
        {level.dir,
         options.output_directory,
         exported.scene,
         options.settings,
         plan.floors,
         level.overrides,
         plan.spatial ? &*plan.spatial : nullptr},
        {options.threads, &workers},
        output
    );
    require_unchanged_sources(
        level,
        options,
        plan.structures,
        "source level changed during the bake; no manifest was registered"
    );

    return {environment_unavailable};
}
}  // namespace openrac::lighting
