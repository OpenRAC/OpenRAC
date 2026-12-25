// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#pragma once

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>

#include "polaris/assets/textures/texture_pack.h"

namespace openrac::renderer::original_texture_cache {

inline constexpr auto kDirectory = "original-textures-v1";

inline bool opaque(const Rgba8Image& image) {
    if (image.width <= 0 || image.height <= 0
        || image.pixels.size() != std::size_t(image.width) * image.height * 4) {
        return false;
    }

    for (std::size_t alpha = 3; alpha < image.pixels.size(); alpha += 4) {
        if (image.pixels[alpha] != 255) {
            return false;
        }
    }

    return true;
}

inline std::filesystem::path filename(const Rgba8Image& image) {
    return std::format("{:016x}.bin", texture_pack::image_hash(image));
}

// A cache entry contains all mip levels as consecutive ASTC 4x4 blocks.
// Its source hash and exact expected size prevent stale and incomplete uploads.
inline std::shared_ptr<const CompressedImage> read(
    const std::filesystem::path& directory, const Rgba8Image& image
) {
    if (directory.empty() || !opaque(image)) {
        return {};
    }

    std::ifstream input(directory / filename(image), std::ios::binary);

    if (!input) {
        return {};
    }

    auto blocks = std::make_shared<CompressedImage>();

    blocks->format = BlockFormat::Astc4x4;
    blocks->width = image.width;
    blocks->height = image.height;
    int width = image.width, height = image.height;

    for (;;) {
        auto& bytes = blocks->levels.emplace_back(block_bytes(BlockFormat::Astc4x4, width, height));

        if (!input.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()))) {
            return {};
        }

        if (width == 1 && height == 1) {
            break;
        }

        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
    }

    if (input.peek() != std::char_traits<char>::eof()) {
        return {};
    }

    return blocks;
}

}  // namespace openrac::renderer::original_texture_cache
