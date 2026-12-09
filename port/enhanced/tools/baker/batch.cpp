// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Probe transport, output verification, and reflection capture for one prepared level.

#include "enhanced/tools/baker/batch.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/log.h"
#include "common/profiler.h"
#include "enhanced/lighting/bake_output_queue.h"
#include "enhanced/lighting/probe_density.h"
#include "enhanced/tools/baker/output/batch_output.h"
#include "enhanced/tools/baker/output/density_stage.h"
#include "enhanced/tools/baker/output/environment_stage.h"
#include "enhanced/tools/baker/output/gi_hint_report.h"
#include "enhanced/tools/baker/output/probe_output.h"
#include "enhanced/tools/baker/output/report.h"
#include "enhanced/tools/baker/output/structure_placement_report.h"
#include "enhanced/tools/baker/planning/batch_grids.h"
#include "enhanced/tools/baker/probe_rounding.h"
#include "enhanced/tools/baker/sources/probe_fingerprint.h"

namespace fs = std::filesystem;

namespace openrac::lighting {
namespace {
// Stops the controller on output failure; the queue still owns and drains every later task.
void require_output(Result<void> result) {
    // A failed output step is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

// A resumed reduced grid is reusable only for this exact fine grid and validation policy.
std::string density_identity(
    const ProbeGrid& grid, const bake_detail::ProbeDensitySettings& settings
) {
    return std::format(
        "adaptive_source_hash {}\nadaptive_policy 3 {} {} {}\n",
        grid.settings_hash,
        settings.enabled,
        settings.relative_error,
        settings.absolute_error
    );
}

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

// Prints the planned dense grids of `jobs` and the probe total. Returns the total, in probes.
std::size_t announce_plan(
    const std::vector<BatchJob>& jobs, const BakeSettings& settings, std::ostream& output
) {
    std::size_t dense_probes = 0;
    std::size_t dense_bytes = 0;

    // Count the dense probes.
    for (std::size_t i = 1; i < jobs.size(); ++i) {
        const auto& grid = jobs[i].grid;

        dense_probes += grid.probe_count();
        const auto planes = planned_storage(grid, settings).plane_sizes();

        dense_bytes += std::accumulate(planes.begin(), planes.end(), std::size_t{0});
    }

    const std::size_t total = jobs.front().grid.probe_count() + dense_probes;

    output << "Planned dense GI: " << jobs.size() - 1 << " grids, " << dense_probes << " probes, "
           << dense_bytes << " atlas bytes\n";
    output << "Probe batch probes " << total << '\n' << std::flush;

    return total;
}

// Progress over the whole level, in probes: every grid's, the ones kept counted as done.
struct BatchProgress {
    std::ostream& output;   // Where the progress lines go.
    std::size_t total = 0;  // Probes of every grid.
    std::size_t done = 0;   // Probes baked or kept.
    std::size_t shown = 0;  // Probes in the last progress line.
};

// Prints `now` probes done when it moved far enough since the last line.
void report_done(BatchProgress& progress, std::size_t now) {
    // Each half per cent at most: a level has up to a few million probes.
    if (progress.total > 0
        && (now == progress.total || (now - progress.shown) * 200 >= progress.total)) {
        progress.output << "Probes " << now << '/' << progress.total << '\n' << std::flush;
        progress.shown = now;
    }
}

// What the grid loop of one batch shares: its inputs, the output queue, the verified coarse
// field and the progress.
struct BatchLoop {
    const scene::LevelData& level;        // The level being baked.
    const ProbeBatchOptions& options;     // The batch's options.
    const ProbeBakeReport& descriptions;  // Shared scene and material report text.
    const std::vector<bake_detail::ProbeDensityReceiver>& receivers;  // Density evidence.
    BakeThreadPool& workers;                                          // The shared compute pool.
    BakeOutputQueue& outputs;                                         // Ordered output controllers.
    std::optional<ProbeVolume>& coarse;  // The verified coarse field, once there is one.
    BatchProgress& progress;             // Progress over the level.
};

// The probes of a resumed density grid's kept report must name `identity`.
void require_density_policy(const BatchJob& job, const std::string& identity) {
    std::ifstream report_file(job.path.string() + ".txt");
    const std::string report((std::istreambuf_iterator<char>(report_file)), {});

    // Another policy cannot be kept.
    if (report.find(identity) == std::string::npos) {
        throw std::runtime_error("kept probe grid has another density policy");
    }
}

// Checks the finished `bytes` of `job` and keeps them as its grid, counting its probes as done.
// `density` is true when the grid's density policy, `identity`, must match. Throws when the
// cached grid cannot be kept.
void keep_grid(
    BatchLoop& loop,
    const BatchJob& job,
    bool density,
    const std::string& identity,
    const std::vector<std::uint8_t>& bytes
) {
    const RuntimeProbeRounding rounding;
    const auto stored = decode_gpu_probes(bytes);
    const auto expected = planned_storage(job.grid, loop.options.settings);
    auto final_job = job;

    // A format switch must not reuse blocks encoded for another device.
    if (stored.colour_format != expected.colour_format
        || stored.depth_format != expected.depth_format) {
        throw std::runtime_error("kept probe grid has another compression format");
    }

    // A density policy must match the kept report.
    if (density && loop.coarse) {
        require_density_policy(job, identity);
        // Only packed validation is needed to recover a cached adaptive grid header.
        final_job.grid = stored.grid;
    }

    auto checked = verify_batch_file(final_job, bytes);

    // Kept grids must have the same settings.
    if (checked.grid.settings_hash
        != probe_bake_settings_hash(checked.grid, loop.options.settings)) {
        throw std::runtime_error("kept probe grid has other settings");
    }

    // A dense grid is checked against the coarse one.
    if (loop.coarse) {
        validate_probe_pair(*loop.coarse, checked);
    } else {
        loop.coarse = std::move(checked);
    }

    auto& output = loop.progress.output;

    output << "Kept " << job.path.filename().string() << '\n'
           << "Verified " << job.path.filename().string() << '\n'
           << std::flush;
    loop.progress.done += job.grid.probe_count();
    report_done(loop.progress, loop.progress.done);
}

// Keeps the finished file of `job` in a resumed batch when it checks out; otherwise removes what
// is left of it. True when the grid was kept.
bool resume_grid(BatchLoop& loop, const BatchJob& job, bool density, const std::string& identity) {
    // Structure grids are always baked again.
    if (const auto bytes = job.structure ? std::nullopt : finished_bytes(job)) {
        // Cached validation stays ordered without serialising newly baked outputs.
        require_output(loop.outputs.finish());

        // A cached file that does not decode is baked again.
        try {
            keep_grid(loop, job, density, identity, *bytes);
            return true;
        } catch (const std::exception& error) {
            loop.progress.output << "Lighting warning: rebuilding rejected cached grid "
                                 << job.path.filename().string() << ": " << error.what() << '\n'
                                 << std::flush;
        }
    }

    // What is left of a grid the stop cut short (written, its report not yet): baked again.
    fs::remove(job.path);
    fs::remove(job.path.string() + ".txt");

    return false;
}

// Drops the probes of `volume` outside `structure`'s mask or moved through a wall.
void drop_masked_probes(ProbeVolume& volume, const StructureGrid& structure) {
    // Each probe.
    for (std::size_t i = 0; i < volume.probes.size(); ++i) {
        auto& probe = volume.probes[i];
        const auto actual = volume.position(i);
        auto nominal = actual;

        // Its position before relocation.
        for (unsigned a = 0; a < 3; ++a) {
            nominal[a] -= probe.offset[a];
        }

        // Outside the mask, or moved through a wall, the probe is dropped.
        if (!structure.mask[i] || (probe.valid && !structure.relocation_clear(nominal, actual))) {
            probe = {};
        }
    }
}

// Writes and verifies the baked grid `owned` with `density`: the first grid at once, as it is the
// coarse field the others are checked against, the others through the output queue.
void submit_grid_output(
    BatchLoop& loop,
    const std::shared_ptr<ProbeGridOutput>& owned,
    const bake_detail::ProbeDensitySettings& density
) {
    const ProbeGridOutputContext context{
        loop.options,
        loop.descriptions,
        loop.receivers,
        density,
        {loop.level, loop.options.settings, loop.coarse ? &*loop.coarse : nullptr},
        loop.workers
    };

    // Every dependent grid must see a fully verified coarse field.
    if (!loop.coarse) {
        auto completed = prepare_probe_grid_output(*owned, context);

        // A failed output is an error.
        if (!completed) {
            throw std::runtime_error(completed.error().message);
        }

        loop.coarse = std::move(completed->coarse);
        loop.progress.output << completed->diagnostics << std::flush;
        return;
    }

    // Joined output controllers own raw maps while submitting compute to the same shared pool.
    require_output(loop.outputs.submit([owned, context] {
        auto completed = prepare_probe_grid_output(*owned, context);

        // A failed output is an error.
        if (!completed) {
            throw std::runtime_error(completed.error().message);
        }

        return std::move(completed->diagnostics);
    }));
}

// Bakes one grid of the batch, or keeps it when a resumed batch finds it finished, and hands it
// to the output queue.
void bake_job(BatchLoop& loop, ProbeBaker& baker, const BatchJob& job, const BatchGridPlan& plan) {
    const auto& density = plan.density;

    require_output(loop.outputs.make_room());
#ifdef OPENRAC_TRACY
    // Formatting the dynamic label should cost nothing in an ordinary bake.
    const profiling::Zone grid_trace(job.path.filename().string());
#endif
    profiling::frame("Probe volumes");
    const auto start = std::chrono::steady_clock::now();
    auto job_density = density;

    job_density.enabled = density.enabled && job.kind != BatchGridKind::Hint;
    const auto identity = density_identity(job.grid, job_density);

    // A resumed batch reuses a finished file when it checks out.
    if (loop.options.resume && resume_grid(loop, job, job_density.enabled, identity)) {
        return;
    }

    auto& progress = loop.progress;

    progress.output << "Baking " << job.path.filename().string() << '\n' << std::flush;
    auto volume = baker.bake(
        job.grid,
        [&](std::size_t baked, std::size_t) { report_done(progress, progress.done + baked); },
        loop.options.threads
    );

    // Structure grids drop probes outside the mask.
    if (job.structure) {
        drop_masked_probes(volume, plan.structures.grids[*job.structure]);
    }

    progress.done += job.grid.probe_count();
    report_done(progress, progress.done);
    const auto owned = std::make_shared<ProbeGridOutput>(
        ProbeGridOutput{job.path, std::move(volume), start, identity}
    );

    submit_grid_output(loop, owned, job_density);
}

// Reads back every grid of `jobs` and checks the probe field against the density receivers.
std::vector<ProbeVolume> verified_density_field(
    BatchLoop& loop,
    const std::vector<BatchJob>& jobs,
    const bake_detail::ProbeDensitySettings& density
) {
    std::vector<fs::path> paths;

    paths.reserve(jobs.size());

    // The path of each job.
    for (const auto& job : jobs) {
        paths.push_back(job.path);
    }

    return verify_probe_density_field(
        paths, loop.receivers, density, loop.progress.output, {loop.options.threads, &loop.workers}
    );
}

// The density receivers on the floors of `plan`; none when density is off or there are no floors.
std::vector<bake_detail::ProbeDensityReceiver> density_receivers(
    const BakeSceneExport& exported, const BatchGridPlan& plan, const ProbeBatchOptions& options
) {
    // Density checks need receivers on the floors.
    if (!plan.density.enabled || plan.floors.empty()) {
        return {};
    }

    return bake_detail::probe_density_receivers(
        exported.scene, plan.floors, plan.layout, options.settings, options.threads
    );
}

// Bakes the level's reflection captures after the GI grids, over the verified density field when
// density is on. True when the environment is unavailable.
bool bake_environment(BatchLoop& loop, const BakeSceneExport& exported, const BatchGridPlan& plan) {
    const auto& options = loop.options;
    std::vector<ProbeVolume> verified_field;

    // With density on, the probe field is checked against the receivers.
    if (plan.density.enabled && !loop.receivers.empty()) {
        verified_field = verified_density_field(loop, plan.jobs, plan.density);
    }

    // A resumed stage regenerates captures only after every GI grid has passed read-back checks.
    if (options.resume) {
        std::filesystem::remove(options.output_directory / "environment.orpe");
        std::filesystem::remove(options.output_directory / "environment.orpe.tmp");
    }

    return bake_level_environment(
        {loop.level.dir,
         options.output_directory,
         exported.scene,
         options.settings,
         plan.floors,
         verified_field,
         loop.level.overrides,
         plan.spatial ? &*plan.spatial : nullptr},
        {options.threads, &loop.workers},
        loop.progress.output
    );
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): six parameters of a cross-file API (batch.h).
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

    // Coordinated levels borrow one process-wide budget instead of creating competing pools.
    if (!options.pool) {
        local_workers = std::make_unique<BakeThreadPool>(options.threads);
    }

    auto& workers = options.pool ? *options.pool : *local_workers;

    // Both stages read the same immutable export after interior sources have been prepared.
    auto baker = std::make_unique<ProbeBaker>(
        exported.scene, options.settings, options.threads, &workers, &emission_cache
    );
    const auto plan =
        plan_batch_grids(exported, sparse_grid, options, {options.threads, &workers}, output);
    const auto receivers = density_receivers(exported, plan, options);

    require_unchanged_sources(
        level, options, plan.structures, "source level changed during planning; no batch started"
    );
    const ProbeBakeReport descriptions(level, exported, options.settings, options.light_set);
    std::optional<ProbeVolume> coarse;
    BakeOutputQueue outputs(output);
    BatchProgress progress{output, announce_plan(plan.jobs, options.settings, output)};
    BatchLoop loop{level, options, descriptions, receivers, workers, outputs, coarse, progress};

    // Bake each job.
    for (const auto& job : plan.jobs) {
        bake_job(loop, *baker, job, plan);
    }

    require_output(outputs.finish());
    report_gi_hints(options.output_directory, plan.hints, output);
    report_structure_bake(options.output_directory, plan.structures, output);

    // Release GI acceleration before constructing reflection capture state.
    baker.reset();
    const bool environment_unavailable = bake_environment(loop, exported, plan);

    require_unchanged_sources(
        level,
        options,
        plan.structures,
        "source level changed during the bake; no manifest was registered"
    );

    return {plan.jobs.size() - 1, environment_unavailable};
}

}  // namespace openrac::lighting
