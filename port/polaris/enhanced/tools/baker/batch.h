// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The offline tool's prepared-level batch and verification result.

#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <ostream>
#include <string>

#include "polaris/enhanced/tools/baker/sources/level_scene.h"

namespace openrac::lighting {
struct BatchGridPlan;

// One request from the planner; transport options remain fixed for the whole level.
struct ProbeBatchOptions {
    BakeThreadPool* pool = nullptr;  // Borrowed coordinator workers, or null for a private pool.
    std::filesystem::path output_directory;  // Folder the grids are written to.
    std::filesystem::path
        level_directory;  // Optional authored water coastline input for gameplay planning.
    std::filesystem::path level_overrides;  // Folder of the player's level overrides.
    BakeSettings settings;                  // Bake settings.
    // Level light set, and worker threads.
    unsigned light_set = 0, threads = 0;
    // Input hash the plan was made from; a change stops the bake.
    std::uint64_t source_snapshot = 0;
    std::string plan;              // The plan, as JSON.
    std::uint64_t scene_hash = 0;  // Prepared scene identity checked before automatic plan writes.
    // Automatic requests publish registries after full verification.
    bool register_outputs = false;
    // Keep each grid already written and verified in the output folder (a bake that was stopped
    // and started again): it is read back and checked against this plan, and baked again only
    // when it does not match.
    bool resume = false;
};

// Prepared level transport borrowed by the automatic brick stage.
struct PreparedProbeBatch {
    const ProbeBatchOptions& options;
    const BakeSceneExport& exported;
    const ProbeBaker* baker;
    const BatchGridPlan& plan;
    std::function<void(std::size_t, std::size_t)> free_progress;
};

// Completed output counts for registration, after transport and read-back verification.
struct ProbeBatchResult {
    bool environment_unavailable;  // True when reflections could not be baked.
};

// Bake and read back all planned grids, rejecting changed inputs before successful completion.
// Throws on malformed plans, tracing/verification errors, or existing output files (unless
// resuming). Prints "Probe batch probes N" first, then "Probes DONE/N" as the probes are baked
// (each half per cent at most), for the planner's progress.
ProbeBatchResult run_probe_batch(
    const scene::LevelData& level,
    const BakeSceneExport& exported,
    const ProbeGrid& sparse_grid,
    const ProbeBatchOptions& options,
    bake_detail::EmissionAverageCache& emission_cache,
    std::ostream& output
);

}  // namespace openrac::lighting
