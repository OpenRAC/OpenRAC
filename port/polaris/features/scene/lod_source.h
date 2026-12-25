// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string_view>

namespace openrac::scene {

// The optional LOD data is valid only for the original exported mesh's exact vertex order.
inline bool lod_source_matches(const std::filesystem::path& path, std::string_view expected) {
    std::ifstream source(path, std::ios::binary);
    std::uint64_t hash = 14695981039346656037ull;
    std::array<char, 8192> bytes;

    while (source) {
        source.read(bytes.data(), bytes.size());

        for (std::streamsize i = 0; i < source.gcount(); ++i) {
            hash = (hash ^ static_cast<unsigned char>(bytes[i])) * 1099511628211ull;
        }
    }

    return source.eof() && expected == std::format("{:016x}", hash);
}

}  // namespace openrac::scene
