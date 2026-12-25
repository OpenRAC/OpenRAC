// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes a custom map's own pictures as PNG files, the form the scene reads. The pixels are not
// compressed: the files are small and live only in the player's cache.

#pragma once

#include <vector>

#include "assets/online_map/map_file.h"

namespace openrac::assets::online_map {

// Returns `picture` as a PNG file. Its pixels must be as many as its size says.
[[nodiscard]] std::vector<u8> make_png(const Picture& picture);

}  // namespace openrac::assets::online_map
