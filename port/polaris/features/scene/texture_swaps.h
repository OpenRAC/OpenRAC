// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The textures a game swaps in place: which there are, and the number of the one loaded for each.

#pragma once

#include <array>
#include <cstddef>

namespace openrac::scene {

// How many textures a game can swap in place.
inline constexpr std::size_t kTextureSwaps = 2;

// The place of the ship's picture (its paint jobs) in a list of the swapped textures.
inline constexpr std::size_t kShipPaintSwap = 0;

// The place of Clank's picture (his skins) in a list of the swapped textures.
inline constexpr std::size_t kClankSkinSwap = 1;

// The picture the game has loaded for each swapped texture, by the game's number; -1 for none,
// which keeps the one bound.
using TextureVariants = std::array<int, kTextureSwaps>;

// Returns `number` when it names one of `count` pictures, else -1.
constexpr int known_variant(int number, int count) {
    return number >= 0 && number < count ? number : -1;
}

}  // namespace openrac::scene
