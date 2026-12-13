// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A named map supplied by an enabled data pack. It uses a retail level's program and resources,
// with its own world, gameplay and start. The disc and the campaign's memory card stay separate.

#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace openrac::program {

// One map of a data pack, from its map.json or a destinations registry: the retail level it uses,
// where the hero starts, and what the game skips on it.
struct CustomMap {
    std::string id, name;          // The folder id and the name the player sees.
    int level = 0;                 // The retail level whose program and resources it uses.
    std::array<float, 3> spawn{};  // The hero's start: x, y and z in the level.
    float heading = 0.0f;          // The hero's facing at the start, in radians.
    bool skip_movies = true;       // True when the game's movies are skipped on this map.
    bool skip_cutscenes = true;    // True when the cutscenes are skipped on this map.
};

// The stacker's map.json, checked again by the game before any mod data is read.
// Returns false with `error` set when it is not a map for `game` and `version`; `out` is then
// left as it was.
bool parse_custom_map(
    std::string_view text,
    std::string_view game,
    std::string_view version,
    CustomMap& out,
    std::string& error
);

// Isolated destination records with safe, unique folder IDs. Output is unchanged on failure.
bool parse_destinations(
    std::string_view text,
    std::string_view game,
    std::string_view version,
    std::vector<CustomMap>& out,
    std::string& error
);

}  // namespace openrac::program
