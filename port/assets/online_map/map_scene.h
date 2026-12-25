// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Makes what the players see of a custom map: a level folder with the changed ground, buildings and
// plants, which the scene reads before the base map's own files. All names in it are made here; the
// map file names no file.

#pragma once

#include <filesystem>

#include "assets/online_map/map_file.h"

namespace openrac::assets::online_map {

// Returns whether `map` changes anything a level folder holds.
[[nodiscard]] bool has_scene(const MapFile& map);

// Writes the changed files of `map` into the new folder `out`. `level` is the base map's folder,
// made by the extractor from the player's disc. On an error `out` may be left with some files.
[[nodiscard]] Result<void> write_scene(
    const MapFile& map, const std::filesystem::path& level, const std::filesystem::path& out
);

}  // namespace openrac::assets::online_map
