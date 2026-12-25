// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Atomic generated-file output and the build tool's persistent compilation cache.
#pragma once
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "polaris/backends/vulkan/pipelines/shader_package.h"

namespace openrac::shader_compiler {
// Publishes changed bytes atomically; identical files keep their timestamps.
void write_file(const std::filesystem::path& path, std::span<const char> bytes);
// The cache file name of one compilation result.
[[nodiscard]] std::string cache_name(vk::ShaderKey key);
// Missing or damaged entries return no bytes and are compiled again.
[[nodiscard]] std::vector<char> read_cached_program(
    const std::filesystem::path& output, vk::ShaderKey key
);
// Publishes compressed compilation bytes under their compiler-specific source key.
void cache_program(
    const std::filesystem::path& output, vk::ShaderKey key, std::span<const char> bytes
);
}  // namespace openrac::shader_compiler
