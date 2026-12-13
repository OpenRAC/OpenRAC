// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins the text of Ratchet & Clank's diagnostics note (game/rac1/profile.cpp, notes) before its
// refactor: the moby table's range, clock, free slots and classes, and host/collision.c's watched
// queries. The records are made up here; the expected text follows from the format strings.

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "game/common/profile.h"
#include "game/rac1/game_state.h"
#include "game/rac1/host/collision_notes.h"
#include "tests/check.h"

namespace {

// Where the relocated world update time is read; above the moby table.
constexpr std::uint32_t kClockAt = 0x300000;

// The moby table of the test: four records of 0x100 bytes.
constexpr std::uint32_t kFirst = 0x200000;
constexpr std::uint32_t kEnd = kFirst + 4 * 0x100;

// The executable address notes() asked to relocate.
std::uint32_t g_asked = 0;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

// Records the address and sends every read of the clock to kClockAt.
std::uint32_t relocate(std::uint32_t address) {
    g_asked = address;
    return kClockAt;
}

// Writes `value` into `ram` at `address`, as the game would.
template <class T>
void put(std::vector<std::uint8_t>& ram, std::uint32_t address, T value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Writes a moby record: its state byte (+0x20), its spawn frame (+0x38, +0x3C) and its class
// (the high half of the word at +0xA4).
void moby(
    std::vector<std::uint8_t>& ram, std::uint32_t at, std::uint8_t state, std::int16_t oclass
) {
    put(ram, at + 0x20, state);
    put(ram, at + 0x38, std::uint32_t{0x11});
    put(ram, at + 0x3C, std::uint32_t{0x22});
    put(ram, at + 0xA4, static_cast<std::uint32_t>(static_cast<std::uint16_t>(oclass)) << 16);
}

// The note of PAL's level 3 over `ram` and `state`, with `watch` (or none).
std::string note(
    const std::vector<std::uint8_t>& ram,
    OpenracCollWatch* watch,
    const openrac::host::GameState& state = {}
) {
    const auto& profile = openrac::host::game_profile("rac1-pal");
    openrac::host::DiagnosticsInput input;

    input.relocate = relocate;
    input.game = watch;

    return profile.diagnostics(ram, 3, state, input);
}

// The moby table: classes counted in class order, free slots listed with state and spawn frame.
void test_mobys() {
    std::vector<std::uint8_t> ram(32u * 1024 * 1024);
    const auto& a = openrac::game::rac1::kRac1PalLevels[3];

    put(ram, a.moby_first, kFirst);
    put(ram, a.moby_end, kEnd);
    put(ram, kClockAt, std::int32_t{-5});
    moby(ram, kFirst, 0x01, 100);
    moby(ram, kFirst + 0x100, 0xFE, 7);
    moby(ram, kFirst + 0x200, 0x02, -3);
    moby(ram, kFirst + 0x300, 0xFF, 100);

    const std::string got = note(ram, nullptr);

    CHECK(
        got
        == "{\"mobys\":{\"range\":[\"200000\",\"200400\"],\"clock\":-5,\"free\":2,\"free_slots\":"
           "[[\"200100\",254,17,34],[\"200300\",255,17,34]],\"classes\":{\"-3\":1,\"100\":1}}}"
    );
    CHECK(g_asked != 0);

    // A table that is not made of whole records is not walked.
    put(ram, a.moby_end, kEnd - 8);
    CHECK(
        note(ram, nullptr)
        == "{\"mobys\":{\"range\":[\"200000\",\"2003F8\"],\"clock\":-5,\"free\":0,\"free_slots\":"
           "[],\"classes\":{}}}"
    );
}

// More than 24 free slots: all are counted, only 24 listed.
void test_many_free() {
    std::vector<std::uint8_t> ram(32u * 1024 * 1024);
    const auto& a = openrac::game::rac1::kRac1PalLevels[3];

    put(ram, a.moby_first, kFirst);
    put(ram, a.moby_end, kFirst + 30 * 0x100);

    for (std::uint32_t i = 0; i < 30; ++i) {
        moby(ram, kFirst + i * 0x100, 0xFE, 1);
    }

    const std::string got = note(ram, nullptr);
    std::size_t listed = 0;

    for (std::size_t at = got.find("[\"2"); at != std::string::npos;
         at = got.find("[\"2", at + 1)) {
        ++listed;
    }

    // The range's two addresses start with the same text as the slots.
    CHECK(listed == 24 + 1);
    CHECK(got.find("\"free\":30,") != std::string::npos);
}

// The collision watch: its counts, each note up to 16, a hit's class, and NaN as null.
void test_watch() {
    std::vector<std::uint8_t> ram(32u * 1024 * 1024);
    const auto& a = openrac::game::rac1::kRac1PalLevels[3];

    put(ram, a.moby_first, kFirst);
    put(ram, a.moby_end, kFirst + 0x100);
    moby(ram, kFirst, 0x01, 42);

    OpenracCollWatch watch{};

    watch.calls = 9;
    watch.hits = 4;
    watch.count = 2;
    watch.notes[0].entry = 1;
    watch.notes[0].flags = 0xAB;
    watch.notes[0].ignore = 0x1234;
    watch.notes[0].ignore_word = 0xDEADBEEF;
    watch.notes[0].tmpl = 0x10;
    watch.notes[0].result = 1;
    watch.notes[0].out = 0x5000;
    watch.notes[0].a[0] = 1.5f;
    watch.notes[0].a[1] = -2.0f;
    watch.notes[0].a[2] = 0.25f;
    watch.notes[0].b[0] = std::numeric_limits<float>::quiet_NaN();
    watch.notes[0].b[1] = std::numeric_limits<float>::infinity();
    watch.notes[0].b[2] = 1e7f;
    watch.notes[0].output[0] = kFirst;
    watch.notes[0].output[25] = 0xFFFFFFFF;
    watch.notes[1].entry = 5;

    const std::string got = note(ram, &watch);
    const std::string zeros = " 00000000";
    std::string out0 = "00200000";
    std::string out1 = "00000000";

    for (int k = 1; k < 25; ++k) {
        out0 += zeros;
        out1 += zeros;
    }

    out0 += " FFFFFFFF";
    out1 += zeros;

    const std::string expected =
        "{\"mobys\":{\"range\":[\"200000\",\"200100\"],\"clock\":0,\"free\":0,\"free_slots\":[],"
        "\"classes\":{\"42\":1}},\"collision\":{\"calls\":9,\"hits\":4,\"near\":["
        "{\"entry\":1,\"flags\":\"AB\",\"result\":1,\"out\":\"005000\",\"ignore\":[\"001234\","
        "\"DEADBEEF\"],\"template\":\"000010\",\"a\":[1.5,-2,0.25],\"b\":[null,null,1e+07],"
        "\"output\":\""
        + out0
        + "\",\"hit_class\":42},"
          "{\"entry\":5,\"flags\":\"0\",\"result\":0,\"out\":\"000000\",\"ignore\":[\"000000\","
          "\"00000000\"],\"template\":\"000000\",\"a\":[0,0,0],\"b\":[0,0,0],\"output\":\""
        + out1 + "\",\"hit_class\":-1}]}}";

    CHECK(got == expected);

    // The note starts the next tick's watch afresh; with no Ratchet among the mobys it is off.
    CHECK(watch.calls == 0 && watch.hits == 0 && watch.count == 0 && watch.rr == 0.0f);

    // A count past the array stops at its 16 notes; Ratchet (class 0) centres the watch, 3 round.
    openrac::host::GameState state;
    openrac::host::LiveMoby other;
    openrac::host::LiveMoby ratchet;

    other.class_id = 5;
    other.matrix[12] = 9.0f;
    ratchet.matrix[12] = 1.0f;
    ratchet.matrix[13] = 2.0f;
    ratchet.matrix[14] = 3.0f;
    state.mobys = {other, ratchet};
    watch.count = 40;

    const std::string full = note(ram, &watch, state);
    std::size_t entries = 0;

    for (std::size_t at = full.find("\"entry\""); at != std::string::npos;
         at = full.find("\"entry\"", at + 1)) {
        ++entries;
    }

    CHECK(entries == 16);
    CHECK(watch.point[0] == 1.0f && watch.point[1] == 2.0f && watch.point[2] == 3.0f);
    CHECK(watch.rr == 9.0f);
}

}  // namespace

int main() {
    test_mobys();
    test_many_free();
    test_watch();
    return openrac::test::result();
}
