// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Owned probe-file payloads and unchanged runtime-rounding verification for synchronous or queued output.

#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/json.h"
#include "common/result.h"
#include "polaris/enhanced/lighting/bake.h"
#include "polaris/features/scene/level.h"

namespace openrac::lighting {
// Validates the published result and returns its matching regional manifest.
json::Value verify_probe_registry(const std::filesystem::path& root, const json::Value& result);
// Resolves the verified bake's probe files, sparse first, and rejects duplicates and escaping paths.
std::vector<std::filesystem::path> registered_probe_files(
    const std::filesystem::path& root, const json::Value& result
);
// Decodes the checked files and verifies their common scene identity.
std::vector<ProbeVolume> load_registered_probes(
    std::span<const std::filesystem::path> files, const json::Value& result, bool gpu_only = false
);

// Counts captured before the controller releases its expanded volume.
struct ProbeOutputCounts {
    std::size_t total = 0;      // Allocated probes, including invalid entries.
    std::size_t valid = 0;      // Probes providing lighting support.
    std::size_t relocated = 0;  // Individually relocated probes.
};

// One owned grid output; queue callbacks share ownership without copying its encoded payloads.
struct ProbeFileOutput {
    std::filesystem::path path;       // Fixed batch-owned output filename.
    ProbeGrid grid;                   // Exact final grid identity, including density changes.
    std::vector<std::uint8_t> bytes;  // GPU-format payload to write and compare on readback.
    std::string report;               // Controller-formatted invariant and density-policy text.
    ProbeOutputCounts counts;         // Original expanded-volume counts.
    std::chrono::steady_clock::time_point started;  // Includes baking, queueing and verification.
};

// Immutable context borrowed until the output queue drains.
struct ProbeOutputContext {
    const scene::LevelData& level;  // Original receiver geometry for coverage diagnostics.
    const BakeSettings& settings;   // Shared settings for runtime-rounding identity verification.
};

// Checks the saved file checksum, in-memory payload and identity; the caller supplies its existing runtime-rounding guard.
[[nodiscard]] Result<ProbeVolume> verify_probe_file(
    const std::filesystem::path& path, const ProbeGrid& grid, std::span<const std::uint8_t> encoded
);
// Writes, verifies and reports one owned output before it can be published.
[[nodiscard]] Result<std::string> write_probe_output(
    const ProbeFileOutput& file, const ProbeOutputContext& context
);
}  // namespace openrac::lighting
