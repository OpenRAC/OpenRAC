// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the fields of a map record (game/common/program/custom_map.h) one at a time: the limits
// each one has and the message each refusal gives. custom_map_test checks whole files.
//
// These tests pin today's behaviour for the refactor of game/common/program (24.2): the expected
// messages are the ones the code writes now.

#include <cfloat>
#include <string>
#include <vector>

#include "program/custom_map.h"
#include "tests/check.h"

namespace {

using openrac::program::CustomMap;

// The fields every record here starts with: a rac1 PAL map.
const std::string kHead = R"({"format":1,"game":"rac1","version":"pal",)";

// The message parse_custom_map gives for `fields` after kHead, or "accepted".
std::string message_of(const std::string& fields) {
    CustomMap map;
    std::string error;

    // An accepted record has no message to give.
    if (openrac::program::parse_custom_map(kHead + fields + "}", "rac1", "pal", map, error)) {
        return "accepted";
    }

    return error;
}

// The fields of a good map, with `extra` after them.
std::string good(const std::string& extra = "") {
    return R"("id":"a","name":"A","level":0,"spawn":[1,2,3])" + extra;
}

// A record of another format, game or disc is refused with one message; only rac1 has maps.
void test_the_format_game_and_disc_must_match() {
    const std::string why = "map.json must be format 1 for this game and disc";
    CustomMap map;
    std::string error;

    CHECK(!openrac::program::parse_custom_map(
        R"({"format":2,"game":"rac1","version":"pal",)" + good() + "}", "rac1", "pal", map, error
    ));
    CHECK(error == why);
    CHECK(!openrac::program::parse_custom_map(
        R"({"format":1,"game":"rac2","version":"pal",)" + good() + "}", "rac2", "pal", map, error
    ));
    CHECK(error == why);
}

// The id and name are 1 to 120 bytes with no control character.
void test_the_id_and_name_limits() {
    const std::string why = "map.json needs a non-empty id and name of up to 120 bytes";

    CHECK(message_of(R"("id":"","name":"A","level":0,"spawn":[1,2,3])") == why);
    CHECK(
        message_of(
            R"("id":"a","name":")" + std::string(120, 'n') + R"(","level":0,"spawn":[1,2,3])"
        )
        == "accepted"
    );
    CHECK(
        message_of(
            R"("id":"a","name":")" + std::string(121, 'n') + R"(","level":0,"spawn":[1,2,3])"
        )
        == why
    );
    CHECK(message_of(R"("id":"a\tb","name":"A","level":0,"spawn":[1,2,3])") == why);
    CHECK(message_of(R"("id":7,"name":"A","level":0,"spawn":[1,2,3])") == why);
}

// The level is a whole number from 0 to 18; 18.0 counts as whole.
void test_the_level_limits() {
    const std::string why = "map level must be an integer from 0 to 18";

    CHECK(message_of(R"("id":"a","name":"A","level":18.0,"spawn":[1,2,3])") == "accepted");
    CHECK(message_of(R"("id":"a","name":"A","level":19,"spawn":[1,2,3])") == why);
    CHECK(message_of(R"("id":"a","name":"A","spawn":[1,2,3])") == why);
}

// The spawn is three numbers no larger than a float holds.
void test_the_spawn_limits() {
    const std::string why = "map spawn must contain three finite coordinates";
    const std::string most = std::to_string(FLT_MAX);

    CHECK(message_of(R"("id":"a","name":"A","level":0,"spawn":[1,2,)" + most + "]") == "accepted");
    CHECK(message_of(R"("id":"a","name":"A","level":0,"spawn":[1,2,3,4])") == why);
    CHECK(message_of(R"("id":"a","name":"A","level":0,"spawn":{"x":1})") == why);
}

// A null heading counts as none; a heading that is not a number is refused.
void test_the_heading() {
    CustomMap map;
    std::string error;

    CHECK(
        openrac::program::parse_custom_map(
            kHead + good(R"(,"heading":null)") + "}", "rac1", "pal", map, error
        )
    );
    CHECK(map.heading == 0.0f);
    CHECK(
        message_of(good(R"(,"heading":"north")")) == "map heading must be a finite angle in radians"
    );
}

// The skip flags are booleans; null counts as absent and keeps the default.
void test_the_skip_flags() {
    CustomMap map;
    std::string error;

    CHECK(
        openrac::program::parse_custom_map(
            kHead + good(R"(,"skip_movies":null,"skip_cutscenes":false)") + "}",
            "rac1",
            "pal",
            map,
            error
        )
    );
    CHECK(map.skip_movies && !map.skip_cutscenes);
    CHECK(message_of(good(R"(,"skip_movies":"yes")")) == "map skip_movies must be true or false");
    CHECK(message_of(good(R"(,"skip_cutscenes":0)")) == "map skip_cutscenes must be true or false");
}

// The list of destinations, as destinations.json holds it.
std::string registry(const std::vector<std::string>& ids) {
    std::string entries;

    // Each id becomes a whole record; a comma goes before each one after the first.
    for (const std::string& id : ids) {
        entries += entries.empty() ? "" : ",";
        entries += kHead;
        entries += R"("id":")";
        entries += id;
        entries += R"(","name":"N","level":1,"spawn":[1,2,3]})";
    }

    return kHead + R"("destinations":[)" + entries + "]}";
}

// The message parse_destinations gives for `text`, or "accepted".
std::string destinations_message(const std::string& text) {
    std::vector<CustomMap> maps;
    std::string error;

    // An accepted list has no message to give.
    if (openrac::program::parse_destinations(text, "rac1", "pal", maps, error)) {
        return "accepted";
    }

    return error;
}

// A destination id is lowercase letters, digits, - and _; 1 to 256 destinations.
void test_destination_ids_and_count() {
    const std::string ids = "destination IDs must be unique folder IDs using lowercase letters, "
                            "digits, - or _";
    const std::string count =
        "destinations.json must contain 1 to 256 Ratchet & Clank destinations for this disc";
    CHECK(destinations_message(registry({"a-b_9"})) == "accepted");
    CHECK(destinations_message(registry({"Harbor"})) == ids);
    CHECK(destinations_message(registry({".."})) == ids);
    CHECK(destinations_message(registry(std::vector<std::string>(256, "x"))) == ids);

    std::vector<std::string> many;

    many.reserve(257);

    // 257 different ids: the count is refused before any id is read.
    for (int n = 0; n < 257; ++n) {
        many.push_back("d" + std::to_string(n));
    }

    CHECK(destinations_message(registry(many)) == count);
    CHECK(destinations_message(R"({"game":"rac1","version":"pal","destinations":[]})") == count);
}

// A bad entry gives that entry's own message.
void test_a_bad_destination_gives_its_own_message() {
    CHECK(
        destinations_message(registry({""}))
        == "map.json needs a non-empty id and name of up to 120 bytes"
    );
}

}  // namespace

int main() {
    test_the_format_game_and_disc_must_match();
    test_the_id_and_name_limits();
    test_the_level_limits();
    test_the_spawn_limits();
    test_the_heading();
    test_the_skip_flags();
    test_destination_ids_and_count();
    test_a_bad_destination_gives_its_own_message();

    return openrac::test::result();
}
