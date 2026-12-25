// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pipeline seed: a pipeline manifest built into the program, made from the manifests of the
// project's own runs (port/tools/pipeline_seed). On a first run, or after a driver change, the
// backend makes these pipelines ahead as their programs link, as it does with the keys a run of
// its own saved, so the first frames compile none (docs/port/RENDER_PERF.md, pipeline-seed).
#pragma once

#include <span>

namespace openrac::vk {

// The seed's bytes: a whole manifest file (pipeline_cache_file.h's format), or none when the
// build has no seed.
[[nodiscard]] std::span<const char> pipeline_seed();

// Tests only: `bytes` (kept by the caller) is the seed in place of the build's; an empty span
// gives the build's back.
void set_test_pipeline_seed(std::span<const char> bytes);

}  // namespace openrac::vk
