// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LZ4 compression of baked lighting assets, and the reader that loads an asset whether it is
// compressed or not, with size limits on both.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace openrac::lighting {
// Largest probe file read, after decompression.
inline constexpr std::size_t kMaxProbeAssetBytes = 512ull * 1024 * 1024;
// Largest environment file read, after decompression.
inline constexpr std::size_t kMaxEnvironmentAssetBytes = 1024ull * 1024 * 1024;

// Returns true when the build has LZ4.
bool bake_lz4_available();
// Returns true when `bytes` start with an LZ4 frame.
bool is_lz4_bake_asset(std::span<const std::uint8_t> bytes);
// Returns an empty vector when a frame would not reduce the file size.
std::vector<std::uint8_t> compress_bake_asset(
    std::span<const std::uint8_t> bytes, int compression_level = 0
);
// Decompresses `frame`. Throws when it is bad or larger than `max_bytes`.
std::vector<std::uint8_t> decompress_bake_asset(
    std::span<const std::uint8_t> frame, std::size_t max_bytes
);
// Reads the file at `path`. Throws when it is larger than `max_bytes` or cannot be read.
std::vector<std::uint8_t> read_bake_asset(const std::filesystem::path& path, std::size_t max_bytes);
}  // namespace openrac::lighting
