// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The custom maps' readers (program/custom_map.h): a data pack's map.json and the destinations
// registry, each field checked before any mod data is read.

#include "custom_map.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "common/json.h"

namespace openrac::program {

namespace {

// Whether `value` is a coordinate or an angle: a finite number that a float can hold.
bool fits_float(const json::Value& value) {
    return value.is_number() && std::isfinite(value.number())
           && std::fabs(value.number()) <= std::numeric_limits<float>::max();
}

// Reads the record's id and name into `map`. False, with `error` set, when either is wrong.
bool read_names(const json::Value& root, CustomMap& map, std::string& error) {
    // The id and the name are both required and are read the same way.
    for (auto [key, value] : {std::pair{"id", &map.id}, std::pair{"name", &map.name}}) {
        // Each is 1 to 120 bytes, with no control character (below 32).
        if (!root[key].is_string() || root[key].string().empty() || root[key].string().size() > 120
            || std::any_of(
                root[key].string().begin(), root[key].string().end(), [](unsigned char c) {
                    return c < 32;
                }
            )) {
            error = "map.json needs a non-empty id and name of up to 120 bytes";
            return false;
        }

        *value = root[key].string();
    }

    return true;
}

// Reads the record's level and spawn into `map`. False, with `error` set, when either is wrong.
bool read_start(const json::Value& root, CustomMap& map, std::string& error) {
    const auto& level = root["level"];

    // The level is one of the game's 19 levels, 0 to 18 (assumed).
    if (!level.is_number() || !std::isfinite(level.number()) || level.number() < 0
        || level.number() >= 19 || std::floor(level.number()) != level.number()) {
        error = "map level must be an integer from 0 to 18";
        return false;
    }

    map.level = static_cast<int>(level.number());
    const auto& spawn = root["spawn"];

    // The spawn is the point the hero starts at: x, y and z.
    if (!spawn.is_array() || spawn.items().size() != 3) {
        error = "map spawn must contain three finite coordinates";
        return false;
    }

    // Each coordinate is checked before it is narrowed to a float.
    for (std::size_t i = 0; i < map.spawn.size(); ++i) {
        // One coordinate a float cannot hold refuses the whole file.
        if (!fits_float(spawn.items()[i])) {
            error = "map spawn must contain three finite coordinates";
            return false;
        }

        map.spawn[i] = static_cast<float>(spawn.items()[i].number());
    }

    return true;
}

// Reads the record's optional heading and skip flags into `map`. False, with `error` set, when
// one that is given is wrong.
bool read_optional(const json::Value& root, CustomMap& map, std::string& error) {
    // The heading is optional; without one the hero faces 0.
    if (!root["heading"].is_null()) {
        // A heading that is given has to fit a float.
        if (!fits_float(root["heading"])) {
            error = "map heading must be a finite angle in radians";
            return false;
        }

        map.heading = static_cast<float>(root["heading"].number());
    }

    // Both skip flags are optional and stay true when the file leaves them out.
    for (auto [key, value] :
         {std::pair{"skip_movies", &map.skip_movies},
          std::pair{"skip_cutscenes", &map.skip_cutscenes}}) {
        // Only a flag the file gives replaces the default.
        if (!root[key].is_null()) {
            // A flag is a JSON boolean, never a number or a string.
            if (root[key].type() != json::Value::Type::Bool) {
                error = std::string("map ") + key + " must be true or false";
                return false;
            }

            *value = root[key].boolean();
        }
    }

    return true;
}

// Validate a map record without changing the caller's output on failure.
bool read_map(
    const json::Value& root,
    std::string_view game,
    std::string_view version,
    CustomMap& out,
    std::string& error
) {
    // Only rac1's map format 1, for this disc, is known; any other file is refused.
    if (!root.is_object() || !root["format"].is_number() || root["format"].number() != 1
        || !root["game"].is_string() || root["game"].string() != game || game != "rac1"
        || !root["version"].is_string() || root["version"].string() != version) {
        error = "map.json must be format 1 for this game and disc";
        return false;
    }

    CustomMap map;

    // The fields are checked in this order; the first that is wrong gives the message.
    if (!read_names(root, map, error) || !read_start(root, map, error)
        || !read_optional(root, map, error)) {
        return false;
    }

    out = std::move(map);

    return true;
}

}  // namespace

bool parse_custom_map(
    std::string_view text,
    std::string_view game,
    std::string_view version,
    CustomMap& out,
    std::string& error
) {
    json::Value root;

    return json::parse(text, root, error) && read_map(root, game, version, out, error);
}

bool parse_destinations(
    std::string_view text,
    std::string_view game,
    std::string_view version,
    std::vector<CustomMap>& out,
    std::string& error
) {
    json::Value root;

    // Text that is not JSON keeps the parser's own error.
    if (!json::parse(text, root, error)) {
        return false;
    }

    const auto& entries = root["destinations"];

    // The registry is rac1's format 1 for this disc, with 1 to 256 destinations.
    if (root["format"].number() != 1 || root["game"].string() != game || game != "rac1"
        || root["version"].string() != version || !entries.is_array() || entries.items().empty()
        || entries.items().size() > 256) {
        error =
            "destinations.json must contain 1 to 256 Ratchet & Clank destinations for this disc";
        return false;
    }

    std::vector<CustomMap> maps;

    // Every destination is read as a map.json is, then its id is checked as a folder name.
    for (const auto& entry : entries.items()) {
        CustomMap map;

        // One bad destination refuses the whole registry, and `out` stays as it was.
        if (!read_map(entry, game, version, map, error)) {
            return false;
        }

        // IDs also name the stack's private subdirectories: never accept paths here.
        if (map.id.empty() || map.id == "." || map.id == ".."
            || std::any_of(
                map.id.begin(),
                map.id.end(),
                [](unsigned char c) {
                    return !(
                        (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
                    );
                }
            )
            || std::any_of(maps.begin(), maps.end(), [&](const auto& old) {
                   return old.id == map.id;
               })) {
            error =
                "destination IDs must be unique folder IDs using lowercase letters, digits, - or _";
            return false;
        }

        maps.push_back(std::move(map));
    }

    out = std::move(maps);

    return true;
}

}  // namespace openrac::program
