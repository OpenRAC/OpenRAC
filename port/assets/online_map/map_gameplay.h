// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Puts a map file's objects, areas, spawn points and settings into the base map's gameplay data, as
// OpenRAC Editor's packer does (openrac/tools/pack_later.py). A pure function: the base map's bytes
// go in, the custom map's come out, or an error and nothing changes.

#pragma once

#include <vector>

#include "assets/online_map/map_file.h"

namespace openrac::assets::online_map {

// The largest gameplay data an online map takes, in bytes: the space the game leaves for it before
// the level data (seen in memory: the same on every map).
constexpr std::size_t kLargestGameplay = 3'407'872;

// The most a map adds to its base map's gameplay data, in bytes. The game copies the data into the
// memory left after the level, up to twice as large there; the fullest map has 1.3 MB left.
constexpr std::size_t kMostAddedGameplay = 524'288;

// Returns the gameplay data `base` (unpacked, at 60 Hz) with the changes of `map`. An error when
// the map does not fit this base map, or names something the base map does not have.
[[nodiscard]] Result<std::vector<u8>> apply_gameplay(const MapFile& map, ByteView base);

}  // namespace openrac::assets::online_map
