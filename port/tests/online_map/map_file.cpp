// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reading a map file: a whole one gives its values, and a wrong one is refused, whichever byte is
// wrong and wherever it ends.

#include "assets/online_map/map_file.h"

#include <limits>
#include <random>

#include "tests/check.h"
#include "tests/online_map/map_bytes.h"

using namespace openrac::assets;
using namespace openrac::assets::online_map;
using openrac::test::Block;
using openrac::test::Bytes;
using openrac::test::map_file;

namespace {

// Where a file's first values stand.
constexpr std::size_t kBaseAt = 12;
constexpr std::size_t kNameAt = 16;
constexpr std::size_t kTableAt = 96;

// Returns a sky and fog block.
std::vector<u8> settings() {
    Bytes out;

    out.add(u32{0x0003'0201}).add(u32{0x0006'0504});

    for (const f32 value : {10.0f, 200.0f, 0.0f, 1.0f, -5.0f}) {
        out.add(value);
    }

    return out.get();
}

// Returns an objects block for a base map of 10: 3 deleted, 4 moved, one more like 5.
std::vector<u8> objects() {
    Bytes out;

    out.add(u16{10}).add(u16{1}).add(u16{1}).add(u16{1}).add(u16{3}).align(sizeof(u32));

    for (const u16 number : {u16{4}, u16{5}}) {
        out.add(number).add(number).add(s16{-1}).add(u16{0});

        for (const f32 value : {1.0f, 2.0f, 3.0f, 0.0f, 0.5f, 0.0f, 1.5f}) {
            out.add(value);
        }

        out.add(s32{64}).add(s32{-1}).add(s32{0}).add(u32{0x0040'4040}).add(u32{0});
    }

    return out.get();
}

// Returns an areas block with one new box.
std::vector<u8> areas() {
    Bytes out;

    out.add(u16{0}).add(u16{1}).add(u16{0}).add(u16{0xFFFF});

    for (const f32 value :
         {2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 5.0f, 6.0f, 7.0f}) {
        out.add(value);
    }

    return out.get();
}

// Returns a list of the first eight boxes as spawn points.
std::vector<u8> spawns() {
    Bytes out;

    out.add(u16{8});

    for (u16 box = 0; box < 8; ++box) {
        out.add(box);
    }

    return out.get();
}

// Returns a buildings block for a base map of 6: one gone, one moved.
std::vector<u8> instances() {
    Bytes out;

    out.add(u16{6}).add(u16{1}).add(u16{1}).add(u16{0}).add(u16{2}).align(sizeof(u32));
    out.add(u16{3}).add(u16{0});

    for (const f32 value :
         {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 8.0f, 9.0f, 1.0f}) {
        out.add(value);
    }

    return out.get();
}

// Returns a file with every small block.
std::vector<u8> whole_file() {
    return map_file(
        {{"OBJS", objects()},
         {"AREA", areas()},
         {"SPWN", spawns()},
         {"SETT", settings()},
         {"TIES", instances()},
         {"SHRB", instances()}}
    );
}

// Returns whether `file` is refused.
bool refused(const std::vector<u8>& file) {
    return !read_map(file).has_value();
}

// Returns `file` with `value` over what is at `at`.
template <typename T>
std::vector<u8> with(std::vector<u8> file, std::size_t at, T value) {
    std::memcpy(file.data() + at, &value, sizeof(T));

    return file;
}

// A whole file gives the values it holds.
void reads_a_whole_file() {
    const openrac::Result<MapFile> map = read_map(whole_file());

    CHECK(map.has_value());

    // The checks below read the map.
    if (!map.has_value()) {
        std::fprintf(stderr, "%s\n", map.error().message.c_str());
        return;
    }

    CHECK(map->base == 40 && map->name == "Test Map" && map->maker == "Tester");
    CHECK(map->objects->base_count == 10 && map->objects->deleted == std::vector<u16>{3});
    CHECK(map->objects->changed.at(0).number == 4 && map->objects->added.at(0).number == 5);
    CHECK(map->objects->changed[0].place[2] == 3.0f && map->objects->changed[0].scale == 1.5f);
    CHECK(map->areas->added.at(0).number == kNoArea && map->areas->added[0].centre[0] == 5.0f);
    CHECK(map->spawns.size() == 8);
    CHECK(map->settings->fog[0] == 4 && map->settings->values[4] == -5.0f);
    CHECK(map->ties->removed == std::vector<u16>{2} && map->shrubs->changed.at(0).number == 3);
    CHECK(!map->collision.has_value() && !map->ground.has_value() && !map->photo.has_value());
}

// Each wrong value in the header or a block refuses the file.
void refuses_wrong_values() {
    const std::vector<u8> good = map_file({{"SETT", settings()}});
    const std::size_t block = kTableAt + 16;

    CHECK(!refused(good));
    CHECK(refused({}));
    CHECK(refused(with(good, 0, u8{'X'})));
    CHECK(refused(with(good, kBaseAt, u16{39})));
    CHECK(refused(with(good, kBaseAt, u16{50})));
    CHECK(refused(with(good, kNameAt, u8{0})));
    CHECK(refused(with(good, kNameAt, u8{'\n'})));
    CHECK(refused(with(good, kNameAt, u8{0x80})));
    CHECK(refused(with(good, kTableAt, u32{0x5858'5858})));
    CHECK(refused(with(good, kTableAt + 4, u32{0xFFFF'FFF0})));
    CHECK(refused(with(good, kTableAt + 8, u32{0xFFFF'FFFF})));
    CHECK(refused(with(good, block + 8, std::numeric_limits<f32>::quiet_NaN())));
    CHECK(refused(with(good, block + 8, std::numeric_limits<f32>::infinity())));
    CHECK(refused(map_file({{"SETT", settings()}, {"SETT", settings()}})));
    CHECK(refused(map_file({})));

    const openrac::Result<MapFile> newer = read_map(map_file({{"NEWS", settings()}}));

    CHECK(!newer.has_value() && newer.error().message.find("newer OpenRAC") != std::string::npos);
}

// A file cut anywhere is refused, also when its header says the cut size.
void refuses_a_cut_file() {
    constexpr std::size_t kSizeAt = 8;

    const std::vector<u8> good = whole_file();

    for (std::size_t size = 0; size < good.size(); ++size) {
        std::vector<u8> cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size));

        CHECK(refused(cut));

        // The size is there to change.
        if (size >= kSizeAt + sizeof(u32)) {
            CHECK(refused(with(cut, kSizeAt, static_cast<u32>(size))));
        }
    }
}

// Files with random wrong bytes never do more than being refused. Run with the sanitizers, this
// finds a read outside the file.
void survives_random_bytes() {
    constexpr int kFiles = 20'000;
    constexpr int kMostWrong = 6;

    const std::vector<u8> good = whole_file();
    std::mt19937 random(1);

    for (int n = 0; n < kFiles; ++n) {
        std::vector<u8> bad = good;

        for (int wrong = 0; wrong <= n % kMostWrong; ++wrong) {
            bad[random() % bad.size()] = static_cast<u8>(random());
        }

        const openrac::Result<MapFile> map = read_map(bad);

        CHECK(!map.has_value() || (map->base >= kFirstBase && map->base <= kLastBase));
    }
}

}  // namespace

int main() {
    reads_a_whole_file();
    refuses_wrong_values();
    refuses_a_cut_file();
    survives_random_bytes();

    return openrac::test::result();
}
