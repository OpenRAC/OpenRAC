// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Makes a map file's collision block, the ground players stand on, from the base map's own block,
// and puts it into the unpacked level. The block is checked as a whole before the game reads it: it
// is a tree of offsets, and the game follows them without a look at where they lead.

#pragma once

#include <span>
#include <vector>

#include "assets/online_map/map_file.h"

namespace openrac::assets::online_map {

// Returns the collision block the steps of `collision` make from the base map's block `base`. An
// error when the block is not the one the maker packed, or is not whole.
[[nodiscard]] Result<std::vector<u8>> rebuild_collision(const Collision& collision, ByteView base);

// Checks that every offset of the collision block `block` leads inside it, to something whole.
[[nodiscard]] Result<void> check_collision(ByteView block);

// Returns the bytes of the collision block in the unpacked level `level`, whose block starts at
// `start`. `starts` are the starts of all the level's parts; the block ends at the next one.
[[nodiscard]] Result<ByteView> find_collision(
    ByteView level, std::size_t start, std::span<const u32> starts
);

}  // namespace openrac::assets::online_map
