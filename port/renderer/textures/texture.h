// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Texture conversion: the console's pixel formats to RGBA8, once, on the CPU,
// when a texture is loaded or first used (OpenGOAL's way; RENDERER.md
// section 5). Each function takes pixels as the game hands them over: in
// raster order (row by row, left to right), which is how a host-to-GS image
// transfer sends a rectangle in its own format. The chip's internal layout
// only matters when a texture is uploaded in one format and read in another
// (an 8-bit texture sent as 32-bit pixels, for instance); reinterpret() below
// handles that case and nothing else needs it.
//
// Alpha: the console's alpha runs from 0 to 0x80 (opaque), and up to 0xFF.
// AlphaScale::Gs keeps that (the direct renderer's shaders read 0x80 as 1.0);
// AlphaScale::Full doubles it, clamped, for ordinary GL use.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "renderer/direct/gs.h"

namespace openrac::renderer {

// An RGBA8 picture on the CPU, four bytes a texel.
struct Rgba8Image {
    int width = 0;                     // Width in texels.
    int height = 0;                    // Height in texels.
    std::vector<std::uint8_t> pixels;  // 4 bytes per texel, top row first

    Rgba8Image() = default;

    // Makes a clear image of `w` x `h` texels; a negative side is an empty image. The size is
    // reckoned in std::size_t: w * h * 4 in int overflows for sizes a garbage TEX0 can claim (up to
    // 32768 x 32768).
    Rgba8Image(int w, int h)
        : width(std::max(w, 0)),
          height(std::max(h, 0)),
          pixels(
              static_cast<std::size_t>(std::max(w, 0)) * static_cast<std::size_t>(std::max(h, 0))
              * 4
          ) {}

    // Returns the texel at `x`, `y` as an RGBA word, R in the low byte.
    [[nodiscard]] std::uint32_t texel(int x, int y) const;
    // Sets the texel at `x`, `y` from an RGBA word, R in the low byte.
    void set_texel(int x, int y, std::uint32_t rgba);
};

// The scale a picture's alpha is in.
enum class AlphaScale {
    Gs,   // 0x80 is opaque, as the chip reads it
    Full  // 0xFF is opaque
};

// RGBA as a little-endian word: R in bits 0-7, A in bits 24-31 (the order
// of a PSMCT32 pixel, and of GL_RGBA bytes in memory).
constexpr std::uint32_t rgba(std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

// Returns `colour` (GS scale) in `scale`: unchanged for Gs, its alpha doubled and capped at 255 for
// Full.
std::uint32_t scale_alpha(std::uint32_t colour, AlphaScale scale);

// One 16-bit pixel (A1 B5 G5 R5) to RGBA, its alpha from TEXA.
std::uint32_t ct16_to_rgba(std::uint16_t pixel, const gs::Texa& texa);

// ---- Direct colour textures ----

// Converts 32-bit RGBA texels, in raster order, to an image at `scale`.
Rgba8Image convert_ct32(
    std::span<const std::uint8_t> data, int width, int height, AlphaScale scale
);
// Converts 24-bit RGB texels (three bytes each), their alpha TEXA's TA0 (or 0 for black with AEM).
Rgba8Image convert_ct24(
    std::span<const std::uint8_t> data,
    int width,
    int height,
    const gs::Texa& texa,
    AlphaScale scale
);
// Converts 16-bit texels (A1 B5 G5 R5), their alpha from TEXA (ct16_to_rgba).
Rgba8Image convert_ct16(
    std::span<const std::uint8_t> data,
    int width,
    int height,
    const gs::Texa& texa,
    AlphaScale scale
);

// ---- Palettes ----
// The colours of a CLUT in index order. A CLUT is itself an image the game
// uploads: 16 entries as an 8 x 2 image, or 256 as a 16 x 16 one. In CSM1
// (the storage the games use) a 256-entry CLUT is stored with bits 3 and 4 of
// the index swapped: entry i is pixel csm1_position(i) of the image.
constexpr std::uint32_t csm1_position(std::uint32_t index) {
    return (index & ~0x18u) | ((index & 0x08u) << 1) | ((index & 0x10u) >> 1);
}

// `data` is the CLUT image in raster order, in its format (PSMCT32 or
// PSMCT16), `image_width` pixels to a row (8 or 16, or wider when the game
// uploads a larger rectangle); `entries` is 16 or 256.
std::vector<std::uint32_t> clut_csm1(
    std::span<const std::uint8_t> data,
    std::uint8_t cpsm,
    int image_width,
    int entries,
    const gs::Texa& texa
);

// The largest texture side the chip samples: TW and TH go up to 10 (1024 texels). The registers
// have room for 15 (32768), which only a garbage write uses.
constexpr int kMaxTextureSide = 1024;

// Any supported format to RGBA8: `palette` is used by the indexed formats
// (PSMT8, PSMT4 and their "H" forms, whose raster data is plain indices). A side
// outside 1..kMaxTextureSide is no texture the chip has: the result is empty
// (0 x 0), never an allocation of gigabytes.
Rgba8Image convert(
    std::span<const std::uint8_t> data,
    std::uint8_t psm,
    int width,
    int height,
    std::span<const std::uint32_t> palette,
    const gs::Texa& texa,
    AlphaScale scale
);

// The palette size of an indexed format (256 or 16), 0 for the others.
int palette_entries(std::uint8_t psm);

// ---- Indexed textures ----
Rgba8Image convert_t8(
    std::span<const std::uint8_t> indices,
    int width,
    int height,
    std::span<const std::uint32_t> palette,
    AlphaScale scale
);
// Two texels per byte, the left one in the low nibble.
Rgba8Image convert_t4(
    std::span<const std::uint8_t> indices,
    int width,
    int height,
    std::span<const std::uint32_t> palette,
    AlphaScale scale
);

// ---- The chip's layout, for textures uploaded in a format they are not read in ----
//
// The GS stores pixels in 8 KB pages of 32 blocks, each block in four
// columns, with an arrangement per format (the chip's public documentation).
// These give a pixel's position in that layout, in 4-bit units from the
// start of block `bp`, for a buffer `bw` 64-pixel units wide. They exist only
// for reinterpret(): the renderer keeps no image of the chip's memory.
namespace swizzle {
// Returns the nibble of chip memory where pixel `x`, `y` of a `psm` buffer lies.
std::uint64_t nibble_address(std::uint8_t psm, int x, int y, std::uint32_t bp, std::uint32_t bw);
}  // namespace swizzle

// Pixels uploaded as a `from_psm` rectangle (raster order, at block `bp`,
// buffer width `from_bw`) read back as a `to_psm` texture of to_width x
// to_height at the same base with buffer width `to_bw`; returned in raster
// order of `to_psm`. Formats: PSMCT32, PSMCT24, PSMCT16, PSMT8, PSMT4.
std::vector<std::uint8_t> reinterpret(
    std::span<const std::uint8_t> data,
    std::uint8_t from_psm,
    int from_width,
    int from_height,
    std::uint32_t from_bw,
    std::uint8_t to_psm,
    int to_width,
    int to_height,
    std::uint32_t to_bw
);

// The same, for a rectangle placed at (`from_x`, `from_y`) of its buffer, read as a texture whose
// base is `to_block` blocks past the rectangle's base: a texture or CLUT the game uploaded inside a
// larger transfer, or a transfer into the middle of a buffer. Texels the rectangle does not cover
// read as 0.
std::vector<std::uint8_t> reinterpret_at(
    std::span<const std::uint8_t> data,
    std::uint8_t from_psm,
    int from_x,
    int from_y,
    int from_width,
    int from_height,
    std::uint32_t from_bw,
    std::uint32_t to_block,
    std::uint8_t to_psm,
    int to_width,
    int to_height,
    std::uint32_t to_bw
);

// Bits of one pixel in a raster transfer: 24 for PSMCT24, 8 and 4 for the
// "H" formats (indices only), otherwise the format's own size.
int raster_bits(std::uint8_t psm);

// Bytes of a width x height rectangle in a format (rounded up for 4-bit).
std::size_t image_bytes(std::uint8_t psm, int width, int height);

// ---- Block-compressed pictures (a texture pack's KTX2 or DDS, docs/port/TEXTURE_PACKS.md) ----

// The GPU block formats a pack's picture is kept in: 4x4 blocks, UNORM (the bytes as they are),
// alpha included. A Basis Universal KTX2 is transcoded to BC7 or ASTC 4x4; a PCSX2 pack's DDS
// keeps its own BC1 to BC3 blocks. None: the texture is uploaded as RGBA8.
enum class BlockFormat : std::uint8_t {
    None,
    Bc7,      // GL_COMPRESSED_RGBA_BPTC_UNORM: desktop GPUs, some phones
    Astc4x4,  // GL_COMPRESSED_RGBA_ASTC_4x4_KHR: phones, Apple
    Bc1,      // GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: a DDS's DXT1, 8 bytes a block
    Bc2,      // GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: a DDS's DXT3
    Bc3,      // GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: a DDS's DXT5
};

// The bytes of one 4x4 block of `format`: 8 for BC1, 16 for the others.
inline std::size_t bytes_per_block(BlockFormat format) {
    constexpr std::size_t kHalfBlock = 8;
    constexpr std::size_t kFullBlock = 16;

    return format == BlockFormat::Bc1 ? kHalfBlock : kFullBlock;
}

// The bytes of one level of `width` x `height` texels in 4x4 blocks of `format`.
inline std::size_t block_bytes(BlockFormat format, int width, int height) {
    const auto blocks = [](int side) {
        return (static_cast<std::size_t>(std::max(side, 1)) + 3) / 4;
    };
    return blocks(width) * blocks(height) * bytes_per_block(format);
}

// The same for a 16-byte block format (BC7, ASTC 4x4).
inline std::size_t block_bytes(int width, int height) {
    return block_bytes(BlockFormat::Bc7, width, height);
}

// A picture in a block format: its mip levels, the first at width x height, each next one half
// the one before (at least a texel), as many as the file had.
struct CompressedImage {
    BlockFormat format = BlockFormat::None;         // The block format of every level.
    int width = 0;                                  // The first level's width in texels.
    int height = 0;                                 // The first level's height in texels.
    std::vector<std::vector<std::uint8_t>> levels;  // Each level's blocks, the first first.

    // The bytes of all its levels.
    [[nodiscard]] std::size_t bytes() const {
        std::size_t total = 0;

        // Sum every mip level, the base included.
        for (const auto& level : levels) {
            total += level.size();
        }

        return total;
    }
};

}  // namespace openrac::renderer
