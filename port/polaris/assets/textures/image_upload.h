// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// An image the game puts in its console's texture memory for the draws that follow. The texture
// pool (texture_pool.h) keeps the last one at each place; a recorded frame (frame_record.h) holds
// those its 2D layer draws with, in their order among the quads.

#pragma once

#include <cstdint>
#include <vector>

#include "polaris/features/direct/gs.h"

namespace openrac::renderer {

// One image: its place, a rectangle of a buffer, and its pixels.
struct ImageUpload {
    std::uint32_t dbp = 0;  // destination base, in 256-byte blocks
    std::uint32_t dbw = 1;  // destination buffer width, in 64-pixel units
    std::uint8_t dpsm = gs::kPsmct32;
    std::uint32_t x = 0;  // destination rectangle
    std::uint32_t y = 0;
    std::uint32_t width = 0;         // its width in pixels
    std::uint32_t height = 0;        // its height in pixels
    std::vector<std::uint8_t> data;  // raster order, in dpsm

    // Past the pages this transfer can replace, as TexturePool::upload_at resolves them.
    [[nodiscard]] std::uint32_t end_block() const;
};

}  // namespace openrac::renderer
