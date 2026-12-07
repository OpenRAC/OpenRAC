// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The gameplay file of a small invented level: its section table, level
// settings, moby instances and classes, and the pvar blocks with the
// loader's moby links and shared data. The test_ functions pin today's behaviour for the
// conventions refactor (characterisation tests).

#include "assets/world/gameplay.h"

#include <cstring>

#include "assets/world/cameras.h"
#include "tests/check.h"

using namespace openrac::assets;

namespace {

using Section = GameplaySection;

// A gameplay file built section by section: each section's offset goes in
// its header slot.
class GameplayBuilder {
public:
    GameplayBuilder() { m_w.resize(0x100); }

    // Starts `section` here (16-aligned) and returns its offset.
    std::size_t begin(Section section) {
        m_w.pad_to(16);
        const auto at = static_cast<u32>(m_w.size());

        m_w.put_at(4 * static_cast<std::size_t>(section), at);
        return at;
    }

    ByteWriter& w() { return m_w; }

    std::vector<u8> bytes() {
        m_w.pad_to(16);
        return m_w.bytes();
    }

private:
    ByteWriter m_w;
};

void put_instance(ByteWriter& w, s32 class_id, s32 pvar, std::array<s32, 3> colour, f32 x) {
    const std::size_t r = w.size();

    w.resize(r + kMobyInstanceSize);
    w.put_at<s32>(r, static_cast<s32>(kMobyInstanceSize));
    w.put_at<s32>(r + 0x18, class_id);
    w.put_at<f32>(r + 0x1c, 0.5f);
    w.put_at<f32>(r + 0x30, x);
    w.put_at<s32>(r + 0x48, -1);
    w.put_at<s32>(r + 0x58, pvar);

    for (std::size_t k = 0; k < 3; ++k) {
        w.put_at<s32>(r + 0x64 + 4 * k, colour[k]);
    }
}

std::vector<u8> invented_level() {
    GameplayBuilder g;
    // Level settings: a blue background, fog from 20 to 150, a ship at (100, 200, 30).
    std::size_t s = g.begin(Section::LevelSettings);

    g.w().resize(s + 0x50);

    for (std::size_t k = 0; k < 3; ++k) {
        g.w().put_at<s32>(s + 4 * k, std::array<s32, 3>{10, 20, 200}[k]);
        g.w().put_at<s32>(s + 0x0c + 4 * k, std::array<s32, 3>{90, 90, 120}[k]);
        g.w().put_at<f32>(s + 0x2c + 4 * k, std::array<f32, 3>{100, 200, 30}[k]);
    }

    g.w().put_at<f32>(s + 0x18, 20.0f);
    g.w().put_at<f32>(s + 0x1c, 150.0f);
    g.w().put_at<f32>(s + 0x28, -40.0f);
    g.w().put_at<s32>(s + 0x3c, 2);

    // Two moby classes.
    s = g.begin(Section::MobyClasses);
    g.w().put<s32>(2);
    g.w().resize(s + 0x10);
    g.w().put<s32>(500);
    g.w().put<s32>(501);

    // Three instances: the second's colour carries past a byte.
    s = g.begin(Section::MobyInstances);
    g.w().put<s32>(3);
    g.w().resize(s + 0x10);
    put_instance(g.w(), 500, 0, {1, 2, 3}, 5.0f);
    put_instance(g.w(), 501, 1, {0x100, 0, 0}, 6.0f);
    put_instance(g.w(), 500, -1, {0, 0, 0}, 7.0f);

    // Two pvar blocks of 8 bytes: block 0's first word names instance 2,
    // block 1's second word takes a shared-data offset.
    s = g.begin(Section::PvarTable);

    for (const s32 v : {0, 8, 8, 8}) {
        g.w().put(v);
    }

    s = g.begin(Section::PvarData);

    for (const s32 v : {2, 77, 1, 0}) {
        g.w().put(v);
    }

    s = g.begin(Section::PvarMobyLinks);

    for (const s32 v : {0, 0, -1, 0}) {
        g.w().put(v);
    }

    // Shared data: 16 bytes, one record pointing block 1 field +4 at offset 8.
    s = g.begin(Section::SharedData);
    g.w().put<s32>(16);
    g.w().put<s32>(1);
    g.w().resize(s + 0x10);
    g.w().put_bytes(std::vector<u8>(16, 0xab));
    g.w().put<u16>(1);
    g.w().put<u16>(4);
    g.w().put<s32>(8);
    // One camera of class 3 at (1, 2, 3) with pvar block 1.
    s = g.begin(Section::Cameras);
    g.w().put<s32>(1);
    g.w().resize(s + 0x10);
    g.w().put<s32>(3);

    for (const f32 v : {1.0f, 2.0f, 3.0f, 0.0f, 0.0f, 1.5f}) {
        g.w().put(v);
    }

    g.w().put<s32>(1);

    return g.bytes();
}

void sections() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);
    const auto ranges = file.sections();

    CHECK(ranges.size() == 8);

    for (std::size_t k = 1; k < ranges.size(); ++k) {
        CHECK(ranges[k - 1].end == ranges[k].start);
    }

    CHECK(ranges.back().end == bytes.size());
    CHECK(file.section(Section::MobyClasses)->size() == 0x20);
    CHECK(!file.section(Section::Cuboids));
    CHECK(gameplay_section_name(Section::PvarTable) != gameplay_section_name(Section::PvarData));
    bool refused = false;

    try {
        GameplayFile other(Game::Rac4, bytes);
    } catch (const AssetError&) {
        refused = true;
    }

    CHECK(refused);  // Deadlocked's layout is not known yet
}

void settings_and_instances() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);
    const LevelSettings l = read_level_settings(file);

    CHECK((l.background_rgb == std::array<s32, 3>{10, 20, 200}));
    CHECK(l.fog_near == 20.0f && l.fog_far == 150.0f && l.death_height == -40.0f);
    CHECK(l.has_ship() && l.ship_path == 2 && l.ship_position[1] == 200.0f);

    CHECK((read_class_list(file, Section::MobyClasses) == std::vector<s32>{500, 501}));
    CHECK(read_class_list(file, Section::TieClasses).empty());
    bool refused = false;

    try {
        read_class_list(file, Section::Cameras);
    } catch (const AssetError&) {
        refused = true;
    }

    CHECK(refused);

    const auto mobys = read_moby_instances(file);

    CHECK(mobys.size() == 3);
    CHECK(mobys[1].class_id == 501 && mobys[2].position[0] == 7.0f && mobys[0].scale == 0.5f);
    CHECK((mobys[0].ambient_rgb() == std::array<u8, 3>{1, 2, 3}));
    // The loader adds the channels as words: 0x100 red carries into green.
    CHECK((mobys[1].ambient_rgb() == std::array<u8, 3>{0, 1, 0}));
}

void pvars() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);

    CHECK((*read_pvar_block(file, 1) == std::vector<u8>{1, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(!read_pvar_block(file, -1));
    const PvarFixups fixups = read_pvar_fixups(file);

    CHECK(fixups.moby_links.size() == 1 && fixups.pointers.empty());
    CHECK(read_pvar_shared_data(file).size() == 16);
    const auto shared = read_pvar_shared_records(file);

    CHECK(
        shared.size() == 1 && shared[0].pvar_index == 1 && shared[0].offset == 4
        && shared[0].data_offset == 8
    );

    auto word = [](const std::vector<u8>& b, std::size_t at) {
        s32 v;
        std::memcpy(&v, b.data() + at, 4);
        return v;
    };
    // Everything created: instance 2 is runtime moby 2.
    const auto all = read_pvars(file);

    CHECK(all.size() == 2 && word(*all[0], 0) == 2 && word(*all[0], 4) == 77);
    CHECK(word(*all[1], 4) == 8);  // the shared-data offset
    // Instance 1 not created: instance 2 becomes runtime moby 1.
    const bool spawned[] = {true, false, true};
    const auto some = read_pvars(file, spawned);

    CHECK(word(*some[0], 0) == 1);
}

void cameras() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);
    const auto list = read_level_cameras(file);

    CHECK(list.size() == 1);
    CHECK(list[0].record.class_id == 3 && list[0].record.position[2] == 3.0f);
    CHECK(list[0].record.rotation[2] == 1.5f);
    CHECK(list[0].pvar && list[0].pvar->size() == 8);
    // An 8-byte block is too short for any camera's header.
    CHECK(!CameraHeader::read(*list[0].pvar));
    // A region tweak block: priority 2, distance 9, mode 4.
    ByteWriter w;

    w.resize(0x58);
    w.put_at<u8>(0x1c, 2);
    w.put_at<f32>(0x24, 9.0f);
    w.put_at<s16>(0x2c, 4);
    const auto tweak = CameraRegionTweak::read(w.bytes());

    CHECK(tweak && tweak->header.priority == 2 && tweak->distance == 9.0f && tweak->mode == 4);
}

// Going Commando's header, laid out as its levels are: 40 offsets, the light bank at 0x04, the
// environment transitions at 0x84 running to the cameras' start at 0x08, the moby instances at
// 0x4C (which no reader here places, so they read as absent).
void going_commando() {
    ByteWriter w;

    w.resize(0xA0);
    const std::size_t lights = 0xC0, transitions = 0x150;

    w.resize(lights);
    w.put<s32>(2);  // two light sets of 0x40 bytes
    w.resize(transitions);
    w.put<s32>(1);
    w.resize(transitions + 0x10);

    for (const f32 v : {276.8f, 239.6f, 129.6f, 25.0f}) {
        w.put(v);  // the bounding circle
    }

    const std::size_t record = w.size();

    for (std::size_t k = 0; k < 16; ++k) {
        w.put<f32>(k % 5 == 0 ? 0.5f : 0.0f);  // the inverse, w = 0.5 here
    }

    w.put<u32>(0x2A2F2F);  // hero colours at t = 0 and 1
    w.put<u32>(0x4B4742);
    w.put<s32>(1);   // hero light sets
    w.put<s32>(-1);  // none: the loader's 0xb
    w.put<u32>(1);   // flags: cross-fade the hero's light
    w.resize(record + 0x80);
    const std::size_t cameras = w.size();

    w.put<s32>(0);
    w.resize(cameras + 0x10);
    w.put_at<u32>(0x04, static_cast<u32>(lights));
    w.put_at<u32>(0x08, static_cast<u32>(cameras));
    w.put_at<u32>(0x4C, 0x40);  // the moby instances: not placed for this game
    w.put_at<u32>(0x84, static_cast<u32>(transitions));
    const auto bytes = w.bytes();

    const GameplayFile file(Game::Rac2, bytes);

    CHECK(file.offset(Section::DirectionalLights) == lights);
    CHECK(file.offset(Section::MobyInstances) == 0);
    CHECK(!file.section(Section::MobyInstances));
    // The transitions end where the (unplaced) cameras start.
    CHECK(file.section(Section::EnvTransitions)->size() == cameras - transitions);
    CHECK(file.section(Section::DirectionalLights)->size() == transitions - lights);
    const auto read = read_env_transitions(file);

    CHECK(read.circles.size() == 1 && read.circles[0][3] == 25.0f);
    CHECK(read.transitions.size() == 1);
    const auto& t = read.transitions[0];

    CHECK(t.inverse[0][0] == 0.5f && t.inverse[3][3] == 0.5f && t.inverse[0][1] == 0.0f);
    CHECK(t.hero_colour[1] == 0x4B4742 && t.hero_light[0] == 1 && t.hero_light[1] == 0xb);
    CHECK(t.lerps_hero_light() && !t.lerps_fog());
}

// Characterisation tests: they pin today's behaviour of the moby instance and pvar readers for the
// conventions refactor.

// A gameplay file with `count` instances in its header and the instances `pvars` (one per pvar
// index), each of record size `size`.
std::vector<u8> instances_level(s32 count, std::initializer_list<s32> pvars, s32 size) {
    GameplayBuilder g;
    const std::size_t s = g.begin(Section::MobyInstances);

    g.w().put<s32>(count);
    g.w().resize(s + 0x10);

    // Each instance takes its pvar index and the record size asked for.
    for (const s32 p : pvars) {
        const std::size_t r = g.w().size();

        put_instance(g.w(), 500, p, {0, 0, 0}, 0.0f);
        g.w().put_at<s32>(r, size);
    }

    return g.bytes();
}

// Whether `f` throws an AssetError.
template <typename F>
bool asset_error(F f) {
    // Run the reader; only an AssetError counts.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// A file with no instance section has no instances, one without pvar data no pvars; a negative
// count or a record of another size is refused.
void test_moby_instances_absent_or_malformed() {
    const std::vector<u8> none = GameplayBuilder().bytes();
    const GameplayFile empty(Game::Rac1, none);
    const std::vector<u8> negative = instances_level(-1, {}, 0x78);
    const std::vector<u8> wrong_size = instances_level(1, {0}, 0x70);

    CHECK(read_moby_instances(empty).empty());
    CHECK(read_pvars(empty).empty());
    GameplayBuilder table_only;

    table_only.begin(Section::PvarTable);
    table_only.w().put<s32>(0);
    const std::vector<u8> no_data = table_only.bytes();

    CHECK(read_pvars(GameplayFile(Game::Rac1, no_data)).empty());
    CHECK(asset_error([&] { read_moby_instances(GameplayFile(Game::Rac1, negative)); }));
    CHECK(asset_error([&] { read_moby_instances(GameplayFile(Game::Rac1, wrong_size)); }));
}

// Two instances using pvars 0 and 3. Table entries: 0 the 8 data bytes, 1 a negative offset, 2 a
// negative size, 3 past the data. Block 0 holds instance 5 and "no moby"; its two words, block 2
// and `bad_offset` are moby links; block 0's word 4 is a pointer.
std::vector<u8> pvar_level(s32 bad_offset) {
    GameplayBuilder g;
    std::size_t s = g.begin(Section::MobyInstances);

    g.w().put<s32>(2);
    g.w().resize(s + 0x10);
    put_instance(g.w(), 500, 0, {0, 0, 0}, 0.0f);
    put_instance(g.w(), 500, 3, {0, 0, 0}, 0.0f);
    g.begin(Section::PvarTable);

    // The four table entries: offset, size.
    for (const s32 v : {0, 8, -1, 4, 0, -1, 100, 8}) {
        g.w().put(v);
    }

    g.begin(Section::PvarData);
    g.w().put<s32>(5);
    g.w().put<s32>(-1);
    g.begin(Section::PvarMobyLinks);

    // The moby links: pvar index, offset; -1 ends the list.
    for (const s32 v : {0, 0, 0, 4, 2, 0, 0, bad_offset, -1, 0}) {
        g.w().put(v);
    }

    g.begin(Section::PvarPointerFixups);

    // The pointer fixups: one, then the end.
    for (const s32 v : {0, 4, -1, 0}) {
        g.w().put(v);
    }

    return g.bytes();
}

// Table entries out of range leave their blocks empty; a link to an instance past the list becomes
// -1 and a "no moby" link stays. A spawned list shorter than the instances creates the rest.
void test_pvar_blocks_out_of_range_stay_empty() {
    const std::vector<u8> bytes = pvar_level(0);
    const auto blocks = read_pvars(GameplayFile(Game::Rac1, bytes));

    CHECK(blocks.size() == 4 && blocks[0] && !blocks[1] && !blocks[2] && !blocks[3]);
    const bool first_only[] = {true};

    CHECK(read_pvars(GameplayFile(Game::Rac1, bytes), first_only).size() == 4);
    CHECK(
        blocks.size() == 4 && blocks[0]
        && (*blocks[0] == std::vector<u8>{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff})
    );
}

// A moby link with a negative offset into a block that exists is refused.
void test_a_negative_fixup_offset_throws() {
    const std::vector<u8> bytes = pvar_level(-4);

    CHECK(asset_error([&] { read_pvars(GameplayFile(Game::Rac1, bytes)); }));
}

// A pvar index whose table entry lies past the file's end gives an empty block.
void test_a_table_entry_past_the_file_gives_an_empty_block() {
    GameplayBuilder g;
    const std::size_t s = g.begin(Section::MobyInstances);

    g.w().put<s32>(1);
    g.w().resize(s + 0x10);
    put_instance(g.w(), 500, 1000, {0, 0, 0}, 0.0f);
    g.begin(Section::PvarTable);
    g.w().put<s32>(0);
    g.w().put<s32>(4);
    g.begin(Section::PvarData);
    g.w().put<s32>(7);
    const std::vector<u8> bytes = g.bytes();
    const auto blocks = read_pvars(GameplayFile(Game::Rac1, bytes));

    CHECK(blocks.size() == 1001 && blocks[0] && blocks[0]->size() == 4 && !blocks[1000]);
}

}  // namespace

int main() {
    sections();
    settings_and_instances();
    pvars();
    cameras();
    going_commando();
    test_moby_instances_absent_or_malformed();
    test_pvar_blocks_out_of_range_stay_empty();
    test_a_negative_fixup_offset_throws();
    test_a_table_entry_past_the_file_gives_an_empty_block();

    return openrac::test::result();
}
