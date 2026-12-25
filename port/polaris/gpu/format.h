// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How the pixels of a texture, or the texels of a buffer, are stored.

#pragma once

#include <cstddef>
#include <cstdint>

namespace openrac::renderer::gpu {

// The channels, their bits and how they are read: as 0 to 1, floats or whole numbers.
enum class Format : std::uint8_t {
    Rgba8,
    R8,
    Rg16,
    Rg16Float,
    Rgba16Float,
    R32Float,
    Rg32Float,
    Rgba32Float,
    Rgb11Float,  // Red and green in 11 bits, blue in 10; no alpha.
    R32Whole,
    Rgba32Whole,
    // Depth, for framebuffers. A device without float depth keeps the float ones in 24 bits.
    Depth24,
    Depth24Stencil8,
    Depth32Float,
    Depth32FloatStencil8,
    // Blocks of 4 x 4 pixels, or 8 x 8 for the last one. Not every device takes every one.
    Bc1,
    Bc2,
    Bc3,
    Bc6Float,
    Bc7,
    Astc4,
    Astc8,
};

// Returns how many bytes a picture of `width` x `height` pixels takes in `format`.
[[nodiscard]] std::size_t picture_bytes(Format format, int width, int height);

// Returns whether `format` stores blocks of pixels, which the GPU cannot shrink or draw to.
[[nodiscard]] bool is_blocks(Format format);

}  // namespace openrac::renderer::gpu
