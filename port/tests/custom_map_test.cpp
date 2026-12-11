// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The custom map and ship destination readers (game/common/program/custom_map.h): what a valid file
// sets, every field a file can get wrong, the disc a file is for, and a duplicate or escaping
// destination. Expected values are the fields written in each test's own JSON.

#include <string>
#include <vector>

#include "check.h"
#include "program/custom_map.h"

namespace {

using openrac::program::CustomMap;
using openrac::program::parse_custom_map;
using openrac::program::parse_destinations;

// The fields every custom map file in these tests starts with.
constexpr const char* kPrefix =
    R"({"format":1,"id":"arena","name":"New arena","game":"rac1","version":"pal",)";

// Two valid destinations of the PAL disc's ship.
constexpr const char* kHarbor =
    R"({"format":1,"game":"rac1","version":"pal","id":"harbor","name":"Harbor","level":2,"spawn":[1,2,3]})";
constexpr const char* kArena =
    R"({"format":1,"game":"rac1","version":"pal","id":"arena","name":"Arena","level":2,"spawn":[4,5,6]})";

// Returns a PAL destination registry holding `entries`, a comma-separated list of destinations.
std::string registry(const std::string& entries) {
    return R"({"format":1,"game":"rac1","version":"pal","destinations":[)" + entries + "]}";
}

// Returns `text` with every "pal" version made "ntsc".
std::string ntsc(std::string text) {
    // Every "pal" becomes "ntsc"; the loop ends when none is left.
    for (auto at = text.find("\"pal\""); at != std::string::npos; at = text.find("\"pal\"")) {
        text.replace(at, 5, "\"ntsc\"");
    }

    return text;
}

// Checks that a valid file sets every field, with the optional ones at their defaults or as given.
void test_a_valid_file_sets_its_fields(CustomMap& map, std::string& error) {
    const std::string prefix = kPrefix;

    CHECK(parse_custom_map(prefix + R"("level":0,"spawn":[20,30,4]})", "rac1", "pal", map, error));
    CHECK(map.id == "arena" && map.name == "New arena" && map.level == 0);
    CHECK(map.spawn[0] == 20 && map.spawn[1] == 30 && map.spawn[2] == 4);
    CHECK(map.heading == 0 && map.skip_movies && map.skip_cutscenes);
    CHECK(parse_custom_map(
        prefix
            + R"("level":18,"spawn":[-2,3,4],"heading":1.25,"skip_movies":false,"skip_cutscenes":false})",
        "rac1",
        "pal",
        map,
        error
    ));
    CHECK(map.level == 18 && map.heading == 1.25f && !map.skip_movies && !map.skip_cutscenes);
}

// Checks that a file with one bad field, or for another disc, is refused and changes nothing.
void test_a_bad_file_is_refused(CustomMap& map, std::string& error) {
    const std::string prefix = kPrefix;

    // Each entry breaks one field: a level out of range, a bad spawn, a bad heading or flag.
    for (const std::string fields :
         {R"("level":19,"spawn":[1,2,3])",
          R"("level":-1,"spawn":[1,2,3])",
          R"("level":0.5,"spawn":[1,2,3])",
          R"("level":true,"spawn":[1,2,3])",
          R"("level":0,"spawn":[1,2])",
          R"("level":0,"spawn":[1,2,"3"])",
          R"("level":0,"spawn":[1,2,1e40])",
          R"("level":0,"spawn":[1,2,3],"heading":1e40)",
          R"("level":0,"spawn":[1,2,3],"skip_movies":1)",
          R"("level":0,"spawn":[1,2,3],"skip_cutscenes":1)"}) {
        CHECK(!parse_custom_map(prefix + fields + "}", "rac1", "pal", map, error));
        CHECK(!error.empty());
        // A rejected file never changes the previously accepted configuration.
        CHECK(map.level == 18 && !map.skip_movies && !map.skip_cutscenes);
    }

    CHECK(!parse_custom_map(prefix + R"("level":0,"spawn":[1,2,3]})", "rac1", "ntsc", map, error));
    CHECK(!parse_custom_map(prefix + R"("level":0,"spawn":[1,2,3]})", "rac2", "pal", map, error));
}

// Checks that a registry lists its destinations, and that a duplicate, empty or other disc's
// registry is refused without replacing the last one.
void test_a_registry_lists_its_destinations(
    std::vector<CustomMap>& destinations, std::string& error
) {
    const std::string harbor = kHarbor;
    const std::string arena = kArena;

    CHECK(parse_destinations(registry(harbor + "," + arena), "rac1", "pal", destinations, error));
    CHECK(
        destinations.size() == 2 && destinations[0].id == "harbor" && destinations[1].spawn[0] == 4
    );
    CHECK(!parse_destinations(registry(harbor + "," + harbor), "rac1", "pal", destinations, error));
    CHECK(destinations.size() == 2);  // invalid registry never partly replaces a valid one
    CHECK(!parse_destinations(registry(""), "rac1", "pal", destinations, error));
    CHECK(!parse_destinations(registry(harbor), "rac1", "ntsc", destinations, error));
}

// Checks that every disc reads its own registry, and that a destination id cannot leave the folder.
void test_each_disc_and_no_escape(std::vector<CustomMap>& destinations, std::string& error) {
    const std::string harbor = kHarbor;

    // Every Ratchet & Clank disc has the ship's destinations, each its own disc's packs.
    CHECK(parse_destinations(ntsc(registry(harbor)), "rac1", "ntsc", destinations, error));
    CHECK(!parse_destinations(ntsc(registry(harbor)), "rac1", "pal1", destinations, error));

    std::string traversal = harbor;

    traversal.replace(traversal.find("harbor"), 6, "../escape");
    CHECK(!parse_destinations(registry(traversal), "rac1", "pal", destinations, error));
}

}  // namespace

int main() {
    CustomMap map;
    std::string error;
    std::vector<CustomMap> destinations;

    test_a_valid_file_sets_its_fields(map, error);
    test_a_bad_file_is_refused(map, error);
    test_a_registry_lists_its_destinations(destinations, error);
    test_each_disc_and_no_escape(destinations, error);

    return openrac::test::result();
}
