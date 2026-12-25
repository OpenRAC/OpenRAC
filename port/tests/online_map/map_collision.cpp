// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The solid ground of a map: a small block made here is taken, and one with an offset that leads
// nowhere is not.

#include "assets/online_map/map_collision.h"

#include <array>
#include <random>

#include "tests/check.h"
#include "tests/online_map/map_bytes.h"

using namespace openrac::assets;
using namespace openrac::assets::online_map;
using openrac::test::Bytes;

namespace {

// The block's head, and in its tree where the slab, the row and the leaf stand.
constexpr std::size_t kHead = 0x40;
constexpr std::size_t kSlab = 0x08;
constexpr std::size_t kRow = 0x10;
constexpr std::size_t kLeaf = 0x20;

// Returns a block with one leaf: four points, a square and a triangle, and one group of walls.
std::vector<u8> small_block() {
    Bytes out;

    out.text("", kHead);
    out.put(0, static_cast<u32>(kHead));
    // The three tables, with one cell each. A slab's place counts words.
    out.add(s16{10}).add(u16{1}).add(static_cast<u16>(kSlab / 4)).align(8);
    out.add(s16{20}).add(u16{1}).add(static_cast<u32>(kRow));
    out.add(s16{30}).add(u16{1}).add(static_cast<u32>(kLeaf << 8 | 2)).align(16);
    // The leaf: two faces, four points, one square.
    out.add(u16{2}).add(u8{4}).add(u8{1});

    for (u32 point = 0; point < 4; ++point) {
        out.add(point * 0x100);
    }

    out.add(u32{0x0102'0100}).add(u32{0x0103'0201}).add(u8{3}).align(16);
    // The walls: a group of one triangle.
    out.put(4, static_cast<u32>(out.size()));
    out.add(u32{1}).text("", 12);
    out.text("", 8).add(u16{1}).add(u16{3}).add(u32{0x20});
    out.text("", 3 * 8).add(u32{0x0002'0100}).align(16);

    return out.get();
}

// Returns a map's ground: `block`, its first 16 bytes from the base map's and the rest its own.
Collision ground_of(const std::vector<u8>& block) {
    constexpr u32 kCopied = 16;

    Collision out;

    out.digest = disc::sha256(block);
    out.size = static_cast<u32>(block.size());
    out.steps = {{StepKind::Copy, kCopied, 0}, {StepKind::Own, out.size - kCopied, 0}};
    out.own.assign(block.begin() + kCopied, block.end());

    return out;
}

// A whole block is taken, and comes out of its steps as it was.
void takes_a_block() {
    const std::vector<u8> block = small_block();
    const openrac::Result<void> good = check_collision(block);

    CHECK(good.has_value());

    // Says what the check did not like.
    if (!good.has_value()) {
        std::fprintf(stderr, "%s\n", good.error().message.c_str());
    }

    const openrac::Result<std::vector<u8>> made = rebuild_collision(ground_of(block), block);

    CHECK(made.has_value() && *made == block);
}

// Steps that make other bytes, or copy from past the base map's block, are refused.
void refuses_wrong_steps() {
    const std::vector<u8> block = small_block();
    Collision ground = ground_of(block);

    ground.digest[0] ^= 1;
    CHECK(!rebuild_collision(ground, block).has_value());

    ground = ground_of(block);
    ground.steps[0].from = static_cast<u32>(block.size()) - 1;
    CHECK(!rebuild_collision(ground, block).has_value());
    ground.steps[0].from = 0xFFFF'FFF8u;
    CHECK(!rebuild_collision(ground, block).has_value());
}

// Every offset that leads out of the block is found.
void refuses_wrong_offsets() {
    const std::vector<u8> good = small_block();

    const auto wrong = [&good](std::size_t at, u32 value) {
        std::vector<u8> bad = good;

        std::memcpy(bad.data() + at, &value, sizeof value);

        return !check_collision(bad).has_value();
    };

    CHECK(wrong(0, 0x50));
    CHECK(wrong(4, 0xFFFF'FFF0u));
    CHECK(wrong(kHead + 4, 0xFFFF));
    CHECK(wrong(kHead + kSlab + 4, 0xFFFF'FFF0u));
    CHECK(wrong(kHead + kRow + 4, 0xFFFF'0002u));
    CHECK(wrong(kHead + kLeaf, 0x01FF'0002u));
    CHECK(wrong(kHead + kLeaf + 0x14, 0x0102'0109u));
}

// A group of walls with more points or triangles than the game has room for is refused.
void refuses_big_walls() {
    const std::vector<u8> good = small_block();
    u32 walls = 0;

    std::memcpy(&walls, good.data() + 4, sizeof walls);

    // The group's triangles and points, each with enough bytes behind them.
    for (const u32 counts : {1025u | 3u << 16, 1u | 257u << 16}) {
        std::vector<u8> bad = good;

        bad.resize(good.size() + 0x1000);
        std::memcpy(bad.data() + walls + 0x18, &counts, sizeof counts);
        CHECK(!check_collision(bad).has_value());
    }
}

// Blocks with random wrong bytes never do more than being refused.
void survives_random_bytes() {
    constexpr int kBlocks = 20'000;

    const std::vector<u8> good = small_block();
    std::mt19937 random(1);

    for (int n = 0; n < kBlocks; ++n) {
        std::vector<u8> bad = good;

        for (int wrong = 0; wrong < 3; ++wrong) {
            bad[random() % bad.size()] = static_cast<u8>(random());
        }

        CHECK(!check_collision(bad).has_value() || bad.size() == good.size());
    }
}

// The level's own block ends where its next part starts.
void finds_the_block() {
    const std::vector<u8> level(0x100);
    const std::array<u32, 4> starts{0x00, 0x20, 0x80, 0xC0};

    const openrac::Result<ByteView> found = find_collision(level, 0x20, starts);

    CHECK(found.has_value() && found->size() == 0x60);
    CHECK(!find_collision(level, 0x200, starts).has_value());
}

}  // namespace

int main() {
    takes_a_block();
    refuses_wrong_steps();
    refuses_wrong_offsets();
    refuses_big_walls();
    survives_random_bytes();
    finds_the_block();

    return openrac::test::result();
}
