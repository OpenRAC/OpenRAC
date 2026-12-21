// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins, for the refactor of game/rac3-pal/profile.cpp, how Up Your Arsenal's PAL profile reads a
// program's state where rac3_profile_test does not look: the bounds that keep a field of view or a
// focal length out, and the moby tables it will not read. The expected values are today's
// behaviour (section 24.2 of CODING_CONVENTIONS.md): the defaults of host::GameState, and the
// numbers this test writes.

#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "game/common/profile.h"
#include "tests/check.h"

// The runtime's program and level-to-level tables, as the test sets them: the level loaded, and no
// relocation of a level's globals.
extern "C" int openrac_guest_overlay(void) {
    return -1;
}

// The loading scene playing (host/tools.c): the ship's.
extern "C" int rac3_loading_scene(void) {
    return 5;
}

extern "C" std::uint32_t openrac_relocate_level_data(int /*from*/, std::uint32_t address) {
    return address;
}

namespace {
using namespace openrac;

// The boot program's places (rac3_profile_test's kBoot): the view block, the moby table's end and
// first words.
constexpr std::uint32_t kViewContext = 0x00225900;
constexpr std::uint32_t kMobyEnd = 0x001DA4A4;
constexpr std::uint32_t kMobyFirst = 0x001DA4A0;

// The view block's offsets of the tangents of half the field of view and of the focal lengths,
// which the profile reads (focal lengths in 1/32 pixels).
constexpr std::uint32_t kTanX = 0xB0;
constexpr std::uint32_t kTanY = 0xB4;
constexpr std::uint32_t kFocalX = 0xC0;
constexpr std::uint32_t kFocalY = 0xD4;

// The size of a moby record, and where the test puts the table.
constexpr std::uint32_t kMobyBytes = 0x100;
constexpr std::uint32_t kTable = 0x00800000;

// The memory the test gives the profile: 32 MiB, as the console's.
constexpr std::size_t kRamBytes = std::size_t{32} << 20;

// Writes `value` at `address` of `ram`.
void put_float(std::vector<std::uint8_t>& ram, std::uint32_t address, float value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Writes `value` at `address` of `ram`.
void put_word(std::vector<std::uint8_t>& ram, std::uint32_t address, std::uint32_t value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Writes a live moby of class 7 at `m`, with a scale of 2, so the profile draws it.
void put_moby(std::vector<std::uint8_t>& ram, std::uint32_t m) {
    const std::int16_t oclass = 7;

    std::memcpy(ram.data() + m + 0xAA, &oclass, sizeof(oclass));
    ram[m + 0x20] = 1;               // the state: alive
    put_float(ram, m + 0x2C, 2.0f);  // the scale
    put_float(ram, m + 0xC0, 1.0f);  // the rows
    put_float(ram, m + 0xD4, 1.0f);
    put_float(ram, m + 0xE8, 1.0f);
}

// Returns the boot program's memory with the view block's tangents and focal lengths set, and a
// moby table of `first` to `end` whose word before the first is `start`.
std::vector<std::uint8_t> memory(
    float tan_x, float focal_x, std::uint32_t start, std::uint32_t first, std::uint32_t end
) {
    std::vector<std::uint8_t> ram(kRamBytes);

    put_float(ram, kViewContext + kTanX, tan_x);
    put_float(ram, kViewContext + kTanY, 0.5f);
    put_float(ram, kViewContext + kFocalX, focal_x / 32.0f);
    put_float(ram, kViewContext + kFocalY, 400.0f / 32.0f);
    put_word(ram, kMobyFirst - 4, start);
    put_word(ram, kMobyFirst, first);
    put_word(ram, kMobyEnd, end);

    return ram;
}

// Returns the state the PAL profile reads from `ram` in the boot program.
host::GameState read(std::span<const std::uint8_t> ram) {
    return host::game_profile("rac3-pal").read_state(ram, -1);
}

// A tangent of 0.05 or less, or 10 or more, leaves both tangents at host::GameState's defaults.
void test_a_field_of_view_out_of_bounds_is_not_taken() {
    const host::GameState low = read(memory(0.05f, 400.0f, 0, 0, 0));
    const host::GameState high = read(memory(10.0f, 400.0f, 0, 0, 0));
    const host::GameState inside = read(memory(0.06f, 400.0f, 0, 0, 0));

    CHECK(low.tan_half_fov_x == 0.63f);
    CHECK(low.tan_half_fov_y == 0.48f);
    CHECK(high.tan_half_fov_x == 0.63f);
    CHECK(inside.tan_half_fov_x == 0.06f);
    CHECK(inside.tan_half_fov_y == 0.5f);
}

// A focal length of 16 pixels or less, or 4096 or more, leaves both at 0.
void test_a_focal_length_out_of_bounds_is_not_taken() {
    const host::GameState low = read(memory(0.5f, 16.0f, 0, 0, 0));
    const host::GameState high = read(memory(0.5f, 4096.0f, 0, 0, 0));
    const host::GameState inside = read(memory(0.5f, 17.0f, 0, 0, 0));

    CHECK(low.focal_x == 0.0f);
    CHECK(low.focal_y == 0.0f);
    CHECK(high.focal_x == 0.0f);
    CHECK(inside.focal_x == 17.0f);
    CHECK(inside.focal_y == 400.0f);
}

// The word before the first moby starts the table only when it lies a whole number of records
// before it; otherwise the table starts at the first moby.
void test_the_table_starts_at_the_word_before_only_when_aligned() {
    auto aligned = memory(0.5f, 400.0f, kTable, kTable + kMobyBytes, kTable + 2 * kMobyBytes);

    auto unaligned =
        memory(0.5f, 400.0f, kTable + 0x80, kTable + kMobyBytes, kTable + 2 * kMobyBytes);

    put_moby(aligned, kTable);
    put_moby(unaligned, kTable);

    const host::GameState from_start = read(aligned);
    const host::GameState from_first = read(unaligned);

    CHECK(from_start.mobys.size() == 1u);
    CHECK(from_first.mobys.empty());
}

// A table that is empty, reversed, past the memory or not a whole number of records gives no
// mobys, and the camera is still read.
void test_a_bad_table_gives_no_mobys() {
    std::vector<std::vector<std::uint8_t>> rams = {
        memory(0.5f, 400.0f, 0, kTable, kTable),
        memory(0.5f, 400.0f, 0, kTable + kMobyBytes, kTable),
        memory(0.5f, 400.0f, 0, kTable, kTable + 2 * kMobyBytes),
        memory(0.5f, 400.0f, 0, kTable, kTable + kMobyBytes + 4),
        memory(0.5f, 400.0f, 0, 0, kTable + kMobyBytes),
    };

    // The third table ends past a memory cut to its first record.
    rams[2].resize(kTable + kMobyBytes);

    // Each table has a live moby at its start, which a good table would draw.
    for (std::vector<std::uint8_t>& ram : rams) {
        put_moby(ram, kTable);

        const host::GameState s = read(ram);

        CHECK(s.mobys.empty());
        CHECK(s.tan_half_fov_y == 0.5f);
    }
}

// A moby whose state byte has its sign bit set is skipped, and the ones after it are read.
void test_a_moby_with_the_sign_bit_set_is_skipped() {
    auto ram = memory(0.5f, 400.0f, 0, kTable, kTable + 3 * kMobyBytes);

    put_moby(ram, kTable);
    put_moby(ram, kTable + kMobyBytes);
    put_moby(ram, kTable + 2 * kMobyBytes);
    ram[kTable + kMobyBytes + 0x20] = 0x80;

    const host::GameState s = read(ram);

    CHECK(s.mobys.size() == 2u);

    // Only the first and the third are left.
    if (s.mobys.size() == 2u) {
        CHECK(s.mobys[0].address == kTable);
        CHECK(s.mobys[1].address == kTable + 2 * kMobyBytes);
    }
}

}  // namespace

int main() {
    test_a_field_of_view_out_of_bounds_is_not_taken();
    test_a_focal_length_out_of_bounds_is_not_taken();
    test_the_table_starts_at_the_word_before_only_when_aligned();
    test_a_bad_table_gives_no_mobys();
    test_a_moby_with_the_sign_bit_set_is_skipped();

    return openrac::test::result();
}
