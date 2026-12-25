// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files that make pipelines share (vk_pipelines.cpp).

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <volk.h>

#include "common/profiler.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

// Returns whether `a` and `b` are the same key, byte for byte.
inline bool same_key(const PipelineKey& a, const PipelineKey& b) {
    // A key is zeroed whole before it is filled, so its bytes, padding included, are the key.
    // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): zeroed whole, its bytes are the key
    return std::memcmp(&a, &b, sizeof a) == 0;
}

// FNV-1a's 64-bit offset basis and prime (documented: the FNV hash's specification).
inline constexpr std::uint64_t kFnvBasis = 0xCBF29CE484222325u;

inline constexpr std::uint64_t kFnvPrime = 0x100000001B3u;

// The keys the manifest holds at most; past it a new key is not added (assumed far above a run's
// few hundred pipelines).
inline constexpr std::size_t kManifestKeys = 4096;

// Returns whether the pre-warm is on (pipeline-prewarm); off, every pipeline is made at its draw.
inline bool prewarm_enabled() {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::PipelinePrewarm);
}

// Returns `key`'s bytes, the manifest's index of it.
inline std::string key_bytes(const PipelineKey& key) {
    return std::string(reinterpret_cast<const char*>(&key), sizeof key);
}

// Returns whether a draw links a new pipeline from parts (vk-pipeline-library): the device links
// them fast and the entry is on; never under the tests' program reuse, whose programs change
// serial.
inline bool libraries_enabled() {
    return g->libraries.enabled && !g->test_program_reuse
           && renderer::render_opt::enabled(renderer::render_opt::Opt::VkPipelineLibrary);
}

// Moves what the workers made into the tables. A whole pipeline whose key is there already keeps
// the one there and is destroyed (a draw made it first while the entry was off), unless the one
// there was linked from parts, which it replaces. A part goes into its library table. `w.mutex`
// must be held; a replaced pipeline is deferred to the frame being recorded.
void take_ready(PipelinePrewarm& w);

// Starts the pre-warm workers, if they are not running: one for each two of the CPU's threads,
// from one to eight, so that a level's pipelines are made in parallel behind its loading screen
// and the game's own threads keep theirs. `w.mutex` must be held.
void start_workers(PipelinePrewarm& w);
// Adds workers while the whole game's programs are made, behind a screen with no game under it: all
// of the CPU's threads but two, up to 16. They end with that work (settle_programs). `w.mutex` must
// be held.
void add_helpers(PipelinePrewarm& w);

}  // namespace openrac::vk::detail
