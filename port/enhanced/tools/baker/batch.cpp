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

    // Coordinated levels borrow one process-wide budget instead of creating competing pools.
    if (!options.pool) {
        local_workers = std::make_unique<BakeThreadPool>(options.threads);
    }

    auto& workers = options.pool ? *options.pool : *local_workers;

    // Both stages read the same immutable export after interior sources have been prepared.
    auto baker = std::make_unique<ProbeBaker>(
        exported.scene, options.settings, options.threads, &workers, &emission_cache
    );
    const auto [jobs, floors, layout, spatial, hints, density, structures] =
        plan_batch_grids(exported, sparse_grid, options, {options.threads, &workers}, output);
    const auto receivers =
        density.enabled && !floors.empty()
            ? bake_detail::probe_density_receivers(
                  exported.scene, floors, layout, options.settings, options.threads
              )
            : std::vector<bake_detail::ProbeDensityReceiver>{};

    // The level must not change while planning.
    if (probe_input_hash(level.dir, level.overrides) != options.source_snapshot
        || structure_hints_hash(level.dir) != structures.source_sha256) {
        throw std::runtime_error("source level changed during planning; no batch started");
    }

    const ProbeBakeReport descriptions(level, exported, options.settings, options.light_set);
    std::optional<ProbeVolume> coarse;
    BakeOutputQueue outputs(output);

    // Progress over the whole level, in probes: every grid's, the ones kept counted as done.
    std::size_t total = 0, done = 0, shown = 0;
    std::size_t dense_probes = 0, dense_bytes = 0;

    const auto planned_storage = [&](const ProbeGrid& grid) {
        ProbeVolume volume;
        volume.grid = grid;

        // A full-resolution grid uses the chosen colour format and RG16 depth.
        if (grid.map_resolution == 6) {
            volume.colour_format = options.settings.texture_format;
            volume.depth_format = ProbeDepthFormat::Rg16;
        }

        return volume;
    };

    // Count the dense probes.
    for (std::size_t i = 1; i < jobs.size(); ++i) {
        const auto& grid = jobs[i].grid;

        dense_probes += grid.probe_count();
        const auto planes = planned_storage(grid).plane_sizes();

        dense_bytes += std::accumulate(planes.begin(), planes.end(), std::size_t{0});
    }

    total = jobs.front().grid.probe_count() + dense_probes;
    output << "Planned dense GI: " << jobs.size() - 1 << " grids, " << dense_probes << " probes, "
           << dense_bytes << " atlas bytes\n";
    output << "Probe batch probes " << total << '\n' << std::flush;
    const auto report_done = [&](std::size_t now) {
        // Each half per cent at most: a level has up to a few million probes.
        if (total > 0 && (now == total || (now - shown) * 200 >= total)) {
            output << "Probes " << now << '/' << total << '\n' << std::flush;
            shown = now;
        }
    };

    // Bake each job.
    for (const auto& job : jobs) {
        require_output(outputs.make_room());
#ifdef OPENRAC_TRACY
        // Formatting the dynamic label should cost nothing in an ordinary bake.
        const profiling::Zone grid_trace(job.path.filename().string());
#endif
        profiling::frame("Probe volumes");
        const auto start = std::chrono::steady_clock::now();
        auto job_density = density;

        job_density.enabled = density.enabled && job.kind != BatchGridKind::Hint;
        const auto identity = density_identity(job.grid, job_density);
        auto final_job = job;

        // A resumed batch reuses a finished file when it checks out.
        if (options.resume) {
            // Structure grids are always baked again.
            if (const auto bytes = job.structure ? std::nullopt : finished_bytes(job)) {
                // Cached validation stays ordered without serialising newly baked outputs.
                require_output(outputs.finish());

                // A cached file that does not decode is baked again.
                try {
                    RuntimeProbeRounding rounding;
                    const auto stored = decode_gpu_probes(*bytes);
                    const auto expected = planned_storage(job.grid);

                    // A format switch must not reuse blocks encoded for another device.
                    if (stored.colour_format != expected.colour_format
                        || stored.depth_format != expected.depth_format) {
                        throw std::runtime_error("kept probe grid has another compression format");
                    }

                    // A density policy must match the kept report.
                    if (job_density.enabled && coarse) {
                        std::ifstream report_file(job.path.string() + ".txt");
                        const std::string report((std::istreambuf_iterator<char>(report_file)), {});

                        // Another policy cannot be kept.
                        if (report.find(identity) == std::string::npos) {
                            throw std::runtime_error("kept probe grid has another density policy");
                        }

                        // Only packed validation is needed to recover a cached adaptive grid header.
                        final_job.grid = stored.grid;
                    }

                    auto checked = verify_batch_file(final_job, *bytes);

                    // Kept grids must have the same settings.
                    if (checked.grid.settings_hash
                        != probe_bake_settings_hash(checked.grid, options.settings)) {
                        throw std::runtime_error("kept probe grid has other settings");
                    }

                    // A dense grid is checked against the coarse one.
                    if (coarse) {
                        validate_probe_pair(*coarse, checked);
                    } else {
                        coarse = std::move(checked);
                    }

                    output << "Kept " << job.path.filename().string() << '\n'
                           << "Verified " << job.path.filename().string() << '\n'
                           << std::flush;
                    done += job.grid.probe_count();
                    report_done(done);
                    continue;
                } catch (const std::exception& error) {
                    output << "Lighting warning: rebuilding rejected cached grid "
                           << job.path.filename().string() << ": " << error.what() << '\n'
                           << std::flush;
                }
            }

            // What is left of a grid the stop cut short (written, its report not yet): baked again.
            fs::remove(job.path);
            fs::remove(job.path.string() + ".txt");
        }

        output << "Baking " << job.path.filename().string() << '\n' << std::flush;
        auto volume = baker->bake(
            job.grid,
            [&](std::size_t baked, std::size_t) { report_done(done + baked); },
            options.threads
        );

        // Structure grids drop probes outside the mask.
        if (job.structure) {
            const auto& structure = structures.grids[*job.structure];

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
                if (!structure.mask[i]
                    || (probe.valid && !structure.relocation_clear(nominal, actual))) {
                    probe = {};
                }
            }
        }

        done += job.grid.probe_count();
        report_done(done);
        auto owned = std::make_shared<ProbeGridOutput>(
            ProbeGridOutput{job.path, std::move(volume), start, identity}
        );
        const ProbeGridOutputContext context{
            options,
            descriptions,
            receivers,
            job_density,
            {level, options.settings, coarse ? &*coarse : nullptr},
            workers
        };

        // Every dependent grid must see a fully verified coarse field.
        if (!coarse) {
            auto completed = prepare_probe_grid_output(*owned, context);

            // A failed output is an error.
            if (!completed) {
                throw std::runtime_error(completed.error().message);
            }

            coarse = std::move(completed->coarse);
            output << completed->diagnostics << std::flush;
        } else {
            // Joined output controllers own raw maps while submitting compute to the same shared pool.
            require_output(outputs.submit([owned, context] {
                auto completed = prepare_probe_grid_output(*owned, context);

                // A failed output is an error.
                if (!completed) {
                    throw std::runtime_error(completed.error().message);
                }

                return std::move(completed->diagnostics);
            }));
        }
    }

    require_output(outputs.finish());
    report_gi_hints(options.output_directory, hints, output);
    report_structure_bake(options.output_directory, structures, output);

    // Release GI acceleration before constructing reflection capture state.
    baker.reset();

    std::vector<ProbeVolume> verified_field;

    // With density on, the probe field is checked against the receivers.
    if (density.enabled && !receivers.empty()) {
        std::vector<fs::path> paths;

        // The path of each job.
        for (const auto& job : jobs) {
            paths.push_back(job.path);
        }

        verified_field = verify_probe_density_field(
            paths, receivers, density, output, {options.threads, &workers}
        );
    }

    // A resumed stage regenerates captures only after every GI grid has passed read-back checks.
    if (options.resume) {
        std::filesystem::remove(options.output_directory / "environment.orpe");
        std::filesystem::remove(options.output_directory / "environment.orpe.tmp");
    }

    const bool environment_unavailable = bake_level_environment(
        {level.dir,
         options.output_directory,
         exported.scene,
         options.settings,
         floors,
         verified_field,
         level.overrides,
         spatial ? &*spatial : nullptr},
        {options.threads, &workers},
        output
    );

    // The level must not change during the bake.
    if (probe_input_hash(level.dir, level.overrides) != options.source_snapshot
        || structure_hints_hash(level.dir) != structures.source_sha256) {
        throw std::runtime_error(
            "source level changed during the bake; no manifest was registered"
        );
    }

    return {jobs.size() - 1, environment_unavailable};
}

}  // namespace openrac::lighting
