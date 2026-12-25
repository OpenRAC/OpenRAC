// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests scene::sequence_frame (polaris/features/scene/moby_pose.h): a Going Commando packed frame unpacked as the
// game's func_002A1130 does, from a small hand-made sequence of two joints.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "polaris/features/scene/moby_pose.h"
#include "tests/check.h"

namespace {

// Where the sequence, its packed table and its one frame sit in the test memory.
constexpr std::uint32_t kSequence = 0x1000;
constexpr std::uint32_t kTable = kSequence + 0x1C + 4;  // after its one frame word
constexpr std::uint32_t kFrame = 0x2000;

// Writes `value` into `ram` at `at`, in the host's byte order.
template <typename T>
void put(std::vector<std::uint8_t>& ram, std::uint32_t at, T value) {
    std::memcpy(ram.data() + at, &value, sizeof value);
}

// Reads a `T` from `bytes` at `at`, in the host's byte order.
template <typename T>
T get(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    T value{};

    std::memcpy(&value, bytes.data() + at, sizeof value);
    return value;
}

// The w the game gives a joint: the rest of the unit length in 1.15.
int rest_of(int x, int y, int z) {
    float rest = 1.0f;

    // Less each square.
    for (const int c : {x, y, z}) {
        const float f = static_cast<float>(c) / 32768.0f;

        rest -= f * f;
    }

    return std::min(static_cast<int>(std::sqrt(std::max(rest, 0.0f)) * 32768.0f), 0x7FFF);
}

// Returns a test memory holding one packed frame of two joints: the sequence, its table and the
// frame.
std::vector<std::uint8_t> packed_sequence() {
    std::vector<std::uint8_t> ram(0x4000, 0);

    ram[kSequence + 0x10] = 1;  // one frame
    ram[kSequence + 0x13] = 0;  // packed, its table right after the frame words
    put<std::uint32_t>(ram, kSequence + 0x1C, 0x10000000u | kFrame);

    // The table: where the streams start (two-byte values at +6, bytes at +4, signs at +8), then
    // each joint's x, y, z with their modes in the low bits, the record counts and one record.
    put<std::uint32_t>(ram, kTable, 6u | (4u << 10) | (8u << 21));
    const std::int16_t base[6] = {0x1000, 0x0001, 0x0002, 0x0003, 0x0000, 0x0002};

    // Each value.
    for (std::uint32_t i = 0; i < 6; ++i) {
        put<std::int16_t>(ram, kTable + 4 + 2 * i, base[i]);
    }

    ram[kTable + 12 + 4] = 0;  // scale records
    ram[kTable + 12 + 5] = 1;  // translation records
    put<std::int16_t>(ram, kTable + 18, 100);
    put<std::int16_t>(ram, kTable + 18 + 6, 1);

    // The frame: 8 ticks long, time 3; two ten-bit values (-5, 7), a byte (3), a two-byte value
    // (0x4000), the signs (joint 1 negative), then the record's control byte and its values.
    put<std::uint16_t>(ram, kFrame, 8);
    put<std::uint16_t>(ram, kFrame + 2, 3);
    put<std::uint32_t>(ram, kFrame + 4, (static_cast<std::uint32_t>(-5) & 0x3FF) | (7u << 10));
    put<std::int8_t>(ram, kFrame + 4 + 4, 3);
    put<std::int16_t>(ram, kFrame + 4 + 6, 0x4000);
    ram[kFrame + 4 + 8] = 0b10;
    ram[kFrame + 4 + 9] = 1 | (2 << 2);  // x adds a byte, y takes two bytes
    put<std::int8_t>(ram, kFrame + 4 + 10, 5);
    ram[kFrame + 4 + 11] = 0x34;
    ram[kFrame + 4 + 12] = 0x12;

    return ram;
}

}  // namespace

// Unpacks the packed frame and checks the plain key it gives; returns 1 when a check failed.
int main() {
    const std::vector<std::uint8_t> ram = packed_sequence();
    const auto out = openrac::scene::sequence_frame(ram, kSequence, 0, 2);

    CHECK(out.size() == 0x30);
    // Its header, as a plain key's.
    CHECK(get<float>(out, 0) == 0.125f);
    CHECK(get<std::int16_t>(out, 4) == 3);
    CHECK(get<std::uint16_t>(out, 6) == 2);
    CHECK(get<std::uint16_t>(out, 8) == 16);
    CHECK(get<std::uint16_t>(out, 0xA) == 0);
    CHECK(get<std::uint16_t>(out, 0xC) == 16);
    CHECK(get<std::uint16_t>(out, 0xE) == 1);
    // Joint 0: kept, a byte times 4, ten bits times 4; w positive.
    CHECK(get<std::int16_t>(out, 0x10) == 0x1000);
    CHECK(get<std::int16_t>(out, 0x12) == 1 + 12);
    CHECK(get<std::int16_t>(out, 0x14) == 2 - 20);
    CHECK(get<std::int16_t>(out, 0x16) == rest_of(0x1000, 13, -18));
    // Joint 1: taken whole, kept, the next ten bits times 4; w negative.
    CHECK(get<std::int16_t>(out, 0x18) == 0x4000);
    CHECK(get<std::int16_t>(out, 0x1A) == 0);
    CHECK(get<std::int16_t>(out, 0x1C) == 2 + 28);
    CHECK(get<std::int16_t>(out, 0x1E) == -rest_of(0x4000, 0, 30));
    // The translation record: a byte times 4 added, two bytes taken, the joint word kept.
    CHECK(get<std::int16_t>(out, 0x20) == 120);
    CHECK(get<std::int16_t>(out, 0x22) == 0x1234);
    CHECK(get<std::int16_t>(out, 0x24) == 0);
    CHECK(get<std::int16_t>(out, 0x26) == 1);
    // Past its frames: none.
    CHECK(openrac::scene::sequence_frame(ram, kSequence, 1, 2).empty());

    return openrac::test::result();
}
