// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pictures the game makes of two others and a mask: each byte comes from the first picture where
// its mask bit is set, else from the second (rac1's and rac2's map: explored parts yellow, the
// rest gray). The made picture changes as the player explores, so a texture pack cannot name it.
// The game's host C hands the two pictures over before the game makes the third, and the texture
// pool dumps and replaces the two instead, then puts the pack's pictures together by the mask.
// Only what is drawn changes: game memory and the original picture stay the game's.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "polaris/assets/textures/texture.h"

namespace openrac::renderer::masked_pictures {

// Two pictures as the game keeps them in its memory, which bytes come from the first, and the
// picture the game makes of them. All four are the same size, in the game's byte order.
struct Layers {
    std::vector<std::uint8_t> set;       // The bytes where the mask bit is set.
    std::vector<std::uint8_t> clear;     // The bytes where it is not.
    std::vector<std::uint8_t> from_set;  // 1 where the made picture takes `set`'s byte, else 0.
    std::vector<std::uint8_t> made;      // The picture the game makes of them.
};

// The most layers kept, the newest first: the game makes one map at a time.
inline constexpr std::size_t kMaxKept = 4;

// Keeps two pictures of the same size and their mask (one bit a byte, lowest bit first). A mask
// of another size keeps nothing. Any thread.
void add(
    std::span<const std::uint8_t> set,
    std::span<const std::uint8_t> clear,
    std::span<const std::uint8_t> mask
);

// The kept layers whose made picture is `bytes` (an upload as the game sent it), or null. Any
// thread.
std::shared_ptr<const Layers> find(std::span<const std::uint8_t> bytes);

// Forgets every kept layer (tests). Any thread.
void forget();

// The two pictures, converted (`set` and `clear`, any size, each maybe a pack's), put together:
// `from_set` is one byte a texel of the game's picture (`width` x `height`, raster order), not 0
// where the texel comes from `set`. The result is as big as the larger of the two pictures; each
// picture and the mask are read at the nearest texel.
Rgba8Image put_together(
    const Rgba8Image& set,
    const Rgba8Image& clear,
    std::span<const std::uint8_t> from_set,
    int width,
    int height
);

}  // namespace openrac::renderer::masked_pictures
