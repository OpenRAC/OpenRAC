// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#pragma once

#include <filesystem>
#include <string>

namespace openrac::lighting {
class BakeThreadPool;

// Encodes the level's original opaque textures as an optional GPU-ready cache.
std::string bake_original_textures(
    const std::filesystem::path& level, const std::filesystem::path& output, BakeThreadPool& workers
);
}  // namespace openrac::lighting
