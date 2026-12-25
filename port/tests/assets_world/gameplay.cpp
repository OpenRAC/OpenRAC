// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The gameplay file of a small invented level: its section table, level
// settings, moby instances and classes, and the pvar blocks with the
// loader's moby links and shared data. The test_ functions pin today's behaviour for the
// conventions refactor (characterisation tests). The expected values are the ones the test writes
// into its invented files.

#include "assets/world/gameplay.h"

#include <cstring>
#include <optional>

#include "assets/world/cameras.h"
#include "tests/check.h"

using namespace openrac::assets;

namespace {

using Section = GameplaySection;

// A gameplay file built section by section: each section's offset goes in
// its header slot.
class GameplayBuilder {
public:
    // Starts the file with its 0x100-byte header of section offsets, all 0.
    GameplayBuilder() { m_w.resize(0x100); }

    // Starts `section` here (16-aligned) and returns its offset.
    std::size_t begin(Section section) {
        m_w.pad_to(16);
        const auto at = static_cast<u32>(m_w.size());

        m_w.put_at(4 * static_cast<std::size_t>(section), at);
        return at;
    }

    // Returns the writer, for the section's contents.
    ByteWriter& w() { return m_w; }

    // Returns the file, padded to 16 bytes.
    std::vector<u8> bytes() {
        m_w.pad_to(16);
        return m_w.bytes();
    }

private:
    // The file so far.
    ByteWriter m_w;
};

// Writes one moby instance record of class `class_id`, pvar index `pvar`, ambient `colour` at x.
void put_instance(ByteWriter& w, s32 class_id, s32 pvar, std::array<s32, 3> colour, f32 x) {
    const std::size_t r = w.size();

    w.resize(r + kMobyInstanceSize);
    w.put_at<s32>(r, static_cast<s32>(kMobyInstanceSize));
    w.put_at<s32>(r + 0x18, class_id);
    w.put_at<f32>(r + 0x1c, 0.5f);
    w.put_at<f32>(r + 0x30, x);
    w.put_at<s32>(r + 0x48, -1);
    w.put_at<s32>(r + 0x58, pvar);

    // The ambient colour, one word a channel.
    for (std::size_t k = 0; k < 3; ++k) {
        w.put_at<s32>(r + 0x64 + 4 * k, colour[k]);
    }
}

// Writes the level settings section.
void put_level_settings(GameplayBuilder& g) {
    // Level settings: a blue background, fog from 20 to 150, a ship at (100, 200, 30).
    const std::size_t s = g.begin(Section::LevelSettings);

    g.w().resize(s + 0x50);

    // Background colour, fog colour and ship position, one channel or axis at a time.
    for (std::size_t k = 0; k < 3; ++k) {
        g.w().put_at<s32>(s + 4 * k, std::array<s32, 3>{10, 20, 200}[k]);
        g.w().put_at<s32>(s + 0x0c + 4 * k, std::array<s32, 3>{90, 90, 120}[k]);
        g.w().put_at<f32>(s + 0x2c + 4 * k, std::array<f32, 3>{100, 200, 30}[k]);
    }

    g.w().put_at<f32>(s + 0x18, 20.0f);
    g.w().put_at<f32>(s + 0x1c, 150.0f);
    g.w().put_at<f32>(s + 0x28, -40.0f);
    g.w().put_at<s32>(s + 0x3c, 2);
}

// Writes the two moby classes and the three instances.
void put_mobys(GameplayBuilder& g) {
    // Two moby classes.
    std::size_t s = g.begin(Section::MobyClasses);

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
}

// Writes the pvar table, the pvar data and the pvar moby links.
void put_pvars(GameplayBuilder& g) {
    // Two pvar blocks of 8 bytes: block 0's first word names instance 2,
    // block 1's second word takes a shared-data offset.
    g.begin(Section::PvarTable);

    // Two table entries: offset 0 size 8, offset 8 size 8.
    for (const s32 v : {0, 8, 8, 8}) {
        g.w().put(v);
    }

    g.begin(Section::PvarData);

    // Block 0's two words, then block 1's.
    for (const s32 v : {2, 77, 1, 0}) {
        g.w().put(v);
    }

    g.begin(Section::PvarMobyLinks);

    // One moby link at block 0's word 0, then the -1 that ends the list.
    for (const s32 v : {0, 0, -1, 0}) {
        g.w().put(v);
    }
}

// Writes the shared data and the one camera.
void put_shared_data_and_camera(GameplayBuilder& g) {
    // Shared data: 16 bytes, one record pointing block 1 field +4 at offset 8.
    std::size_t s = g.begin(Section::SharedData);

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

    // Position, then rotation.
    for (const f32 v : {1.0f, 2.0f, 3.0f, 0.0f, 0.0f, 1.5f}) {
        g.w().put(v);
    }

    g.w().put<s32>(1);
}

// Returns the invented level: settings, two classes, three instances, pvars, shared data, a camera.
std::vector<u8> invented_level() {
    GameplayBuilder g;

    put_level_settings(g);
    put_mobys(g);
    put_pvars(g);
    put_shared_data_and_camera(g);

    return g.bytes();
}

// Checks the section table, a missing section and the refusal of a game whose layout is unknown.
void sections() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);
    const auto ranges = file.sections();

    CHECK(ranges.size() == 8);

    // Each section ends where the next starts.
    for (std::size_t k = 1; k < ranges.size(); ++k) {
        CHECK(ranges[k - 1].end == ranges[k].start);
    }

    CHECK(ranges.back().end == bytes.size());
    const auto classes = file.section(Section::MobyClasses);

    CHECK(classes && classes->size() == 0x20);
    CHECK(!file.section(Section::Cuboids));
    CHECK(gameplay_section_name(Section::PvarTable) != gameplay_section_name(Section::PvarData));
    bool refused = false;

    // Deadlocked's file is refused.
    try {
        const GameplayFile other(Game::Rac4, bytes);
    } catch (const AssetError&) {
        refused = true;
    }

    CHECK(refused);  // Deadlocked's layout is not known yet
}

// Checks the level settings, the class lists and the moby instances read back.
void settings_and_instances() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);
    const LevelSettings l = read_level_settings(file);

    CHECK((l.background_rgb == std::array<s32, 3>{10, 20, 200}));
    CHECK(l.fog_near == 20.0f && l.fog_far == 150.0f && l.death_height == -40.0f);
    // Up Your Arsenal shares the first offset even though its light and scenery tables differ.
    const auto air = read_level_settings(GameplayFile(Game::Rac3, bytes));

    CHECK(air.background_rgb == l.background_rgb && air.fog_rgb == l.fog_rgb);
    CHECK(air.fog_near == l.fog_near && air.fog_far == l.fog_far);
    CHECK(l.has_ship() && l.ship_path == 2 && l.ship_position[1] == 200.0f);

    CHECK((read_class_list(file, Section::MobyClasses) == std::vector<s32>{500, 501}));
    CHECK(read_class_list(file, Section::TieClasses).empty());
    bool refused = false;

    // A section that is not a class list is refused.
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

// Checks the pvar blocks, the fixups, the shared data and the links with some instances not made.
void pvars() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);

    const auto block = read_pvar_block(file, 1);

    CHECK((block && *block == std::vector<u8>{1, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(!read_pvar_block(file, -1));
    const PvarFixups fixups = read_pvar_fixups(file);

    CHECK(fixups.moby_links.size() == 1 && fixups.pointers.empty());
    CHECK(read_pvar_shared_data(file).size() == 16);
    const auto shared = read_pvar_shared_records(file);

    CHECK(
        shared.size() == 1 && shared[0].pvar_index == 1 && shared[0].offset == 4
        && shared[0].data_offset == 8
    );

    // Reads the word at `at` of a pvar block; called by the checks below.
    auto word = [](const std::vector<u8>& b, std::size_t at) {
        s32 v = 0;
        std::memcpy(&v, b.data() + at, 4);
        return v;
    };
    // Everything created: instance 2 is runtime moby 2.
    const auto all = read_pvars(file);

    const auto& all0 = all[0];
    const auto& all1 = all[1];

    CHECK(all.size() == 2 && all0 && word(*all0, 0) == 2 && word(*all0, 4) == 77);
    CHECK(all1 && word(*all1, 4) == 8);  // the shared-data offset
    // Instance 1 not created: instance 2 becomes runtime moby 1.
    const bool spawned[] = {true, false, true};
    const auto some = read_pvars(file, spawned);

    const auto& some0 = some[0];

    CHECK(some0 && word(*some0, 0) == 1);
}

// Checks the camera, its pvar block and a region tweak block.
void cameras() {
    const auto bytes = invented_level();
    const GameplayFile file(Game::Rac1, bytes);
    const auto list = read_level_cameras(file);

    CHECK(list.size() == 1);
    CHECK(list[0].record.class_id == 3 && list[0].record.position[2] == 3.0f);
    CHECK(list[0].record.rotation[2] == 1.5f);
    const auto& pvar = list[0].pvar;

    CHECK(pvar && pvar->size() == 8);
    // An 8-byte block is too short for any camera's header.
    CHECK(pvar && !CameraHeader::read(*pvar));
    // A region tweak block: priority 2, distance 9, mode 4.
    ByteWriter w;

    w.resize(0x58);
    w.put_at<u8>(0x1c, 2);
    w.put_at<f32>(0x24, 9.0f);
    w.put_at<s16>(0x2c, 4);
    const auto tweak = CameraRegionTweak::read(w.bytes());

    CHECK(tweak && tweak->header.priority == 2 && tweak->distance == 9.0f && tweak->mode == 4);
}

// Writes one environment transition: its bounding circle, then its record of 0x80 bytes.
void put_env_transition(ByteWriter& w) {
    // The circle's x, y, z and radius.
    for (const f32 v : {276.8f, 239.6f, 129.6f, 25.0f}) {
        w.put(v);  // the bounding circle
    }

    const std::size_t record = w.size();

    // A 4 x 4 matrix with 0.5 on its diagonal.
    for (std::size_t k = 0; k < 16; ++k) {
        // Every fifth float is on the diagonal.
        w.put<f32>(k % 5 == 0 ? 0.5f : 0.0f);  // the inverse, w = 0.5 here
    }

    w.put<u32>(0x2A2F2F);  // hero colours at t = 0 and 1
    w.put<u32>(0x4B4742);
    w.put<s32>(1);   // hero light sets
    w.put<s32>(-1);  // none: the loader's 0xb
    w.put<u32>(1);   // flags: cross-fade the hero's light
    w.resize(record + 0x80);
}

// Going Commando's header, laid out as its levels are: 40 offsets, the light bank at 0x04, the
// environment transitions at 0x84 running to the cameras' start at 0x08, the moby instances at
// 0x4C (which no reader here places, so they read as absent).
void going_commando() {
    ByteWriter w;

    w.resize(0xA0);
    const std::size_t lights = 0xC0;
    const std::size_t transitions = 0x150;

    w.resize(lights);
    w.put<s32>(2);  // two light sets of 0x40 bytes
    w.resize(transitions);
    w.put<s32>(1);
    w.resize(transitions + 0x10);

    put_env_transition(w);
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
    const auto env_transitions = file.section(Section::EnvTransitions);
    const auto directional_lights = file.section(Section::DirectionalLights);

    CHECK(env_transitions && env_transitions->size() == cameras - transitions);
    CHECK(directional_lights && directional_lights->size() == transitions - lights);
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
    const std::size_t s = g.begin(Section::MobyInstances);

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
    // A copy of the first block, or none when there are no blocks.
    const std::optional<std::vector<u8>> block0 = blocks.empty() ? std::nullopt : blocks[0];

    CHECK(
        blocks.size() == 4 && block0
        && (*block0 == std::vector<u8>{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff})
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

    // A copy of the first block, or none when there are no blocks.
    const std::optional<std::vector<u8>> block0 = blocks.empty() ? std::nullopt : blocks[0];

    CHECK(blocks.size() == 1001 && block0 && block0->size() == 4 && !blocks[1000]);
}

// Two ties share the controller's XY distance. The first group owns both of its members
// and the matching shrub group, regardless of elevation. Distant groups stay unmarked.
void dobbo_building_scenery() {
    ByteWriter w;
    w.resize(0x800);
    constexpr std::size_t kTies = 0x100;
    constexpr std::size_t kTieGroups = 0x300;
    constexpr std::size_t kShrubs = 0x400;
    constexpr std::size_t kShrubGroups = 0x600;
    constexpr std::size_t kMobys = 0x640;

    w.put_at<u32>(0x34, kTies);
    w.put_at<u32>(0x38, kTieGroups);
    w.put_at<u32>(0x40, kShrubs);
    w.put_at<u32>(0x44, kShrubGroups);
    w.put_at<u32>(0x4c, kMobys);
    w.put_at<u32>(kTies, 4);
    w.put_at<u32>(kShrubs, 3);
    w.put_at<u32>(kMobys, 3);
    w.put_at<f32>(kTies + 0x50, 2.0f);
    w.put_at<f32>(kTies + 0x58, 20.0f);
    w.put_at<f32>(kTies + 0xb0, 10.0f);
    w.put_at<f32>(kTies + 0x110, -2.0f);
    w.put_at<f32>(kTies + 0x170, 30.0f);
    w.put_at<u32>(kMobys + 0x38, 3389);
    w.put_at<u32>(kMobys + 0xc0, 3389);
    w.put_at<f32>(kMobys + 0xd8, 27.0f);
    w.put_at<f32>(kMobys + 0x160, 30.0f);

    for (const auto offset : {kTieGroups, kShrubGroups}) {
        w.put_at<u32>(offset, 3);
        w.put_at<u32>(offset + 4, 8);
    }

    w.put_at<u32>(kTieGroups + 0x14, 4);
    w.put_at<u32>(kTieGroups + 0x18, 6);
    w.put_at<u16>(kTieGroups + 0x22, 0x8001);
    w.put_at<u16>(kTieGroups + 0x24, 0x8002);
    w.put_at<u16>(kTieGroups + 0x26, 0x8003);
    w.put_at<s32>(kShrubGroups + 0x14, -1);
    w.put_at<u32>(kShrubGroups + 0x18, 4);
    w.put_at<u16>(kShrubGroups + 0x20, 1);
    w.put_at<u16>(kShrubGroups + 0x22, 0x8002);
    w.put_at<u16>(kShrubGroups + 0x24, 0x8000);

    const auto scenery = read_dobbo_building_scenery(w.bytes());
    CHECK((scenery.ties == std::vector<bool>{true, true, false, false}));
    CHECK((scenery.shrubs == std::vector<bool>{false, true, true}));

    w.put_at<u32>(kTies, 0x40000004);
    CHECK(asset_error([&] { read_dobbo_building_scenery(w.bytes()); }));
    w.put_at<u32>(kTies, 4);
    w.put_at<u16>(kTieGroups + 0x22, 0x8004);
    CHECK(asset_error([&] { read_dobbo_building_scenery(w.bytes()); }));
}

// Each moby of the later games carries its room's ambient colour and directional light set.
void test_placed_moby_lights() {
    constexpr std::size_t kMobys = 0x100;
    ByteWriter w;

    w.resize(kMobys + 0x10 + 2 * 0x88);
    w.put_at<u32>(0x4c, kMobys);
    w.put_at<u32>(kMobys, 2);
    const std::size_t second = kMobys + 0x10 + 0x88;

    w.put_at<f32>(second + 0x40, 1.5f);
    w.put_at<f32>(second + 0x44, -2.f);
    w.put_at<f32>(second + 0x48, 3.f);
    w.put_at<s32>(second + 0x74, 74);
    w.put_at<s32>(second + 0x78, 76);
    w.put_at<s32>(second + 0x7c, 81);
    w.put_at<s32>(second + 0x80, 4);

    const auto lights = read_placed_moby_lights(w.bytes());

    CHECK(lights.size() == 2);
    CHECK((lights[0].colour == std::array<s32, 3>{0, 0, 0}));
    CHECK((lights[1].position == std::array<float, 3>{1.5f, -2.f, 3.f}));
    CHECK((lights[1].colour == std::array<s32, 3>{74, 76, 81}));
    CHECK(lights[1].light == 4);

    w.put_at<u32>(kMobys, 3);
    CHECK(asset_error([&] { read_placed_moby_lights(w.bytes()); }));
    w.put_at<u32>(0x4c, 0);
    CHECK(read_placed_moby_lights(w.bytes()).empty());
}

// A rotated, wide portal can be closer than a narrower portal with a nearer centre.
void test_review_transition() {
    std::array<EnvTransition, 2> volumes{};
    volumes[0].flags = 2;
    volumes[0].inverse = {{{0, 1, 0, 0}, {.25f, 0, 0, 0}, {0, 0, 1, 0}, {-1, 0, 0, 1}}};
    volumes[1].flags = 1;
    volumes[1].inverse = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {-3, -3, 0, 1}}};

    const auto inside = closest_env_transition(volumes, {0, 6, 0});
    CHECK(inside.volume == &volumes[0]);
    CHECK(inside.blend == .75f);
    const auto outside = closest_env_transition(volumes, {0, 9, 0});
    CHECK(outside.volume == &volumes[0]);
    CHECK(outside.blend == 1.f);
    const auto nearer = closest_env_transition(volumes, {3, 3, 0});
    CHECK(nearer.volume == &volumes[1]);
    CHECK(nearer.blend == .5f);
    CHECK(closest_env_transition({}, {0, 0, 0}).volume == nullptr);
}

}  // namespace

// Runs each group of checks.
int main() {
    sections();
    settings_and_instances();
    pvars();
    cameras();
    going_commando();
    test_review_transition();
    test_placed_moby_lights();
    dobbo_building_scenery();
    test_moby_instances_absent_or_malformed();
    test_pvar_blocks_out_of_range_stay_empty();
    test_a_negative_fixup_offset_throws();
    test_a_table_entry_past_the_file_gives_an_empty_block();

    return openrac::test::result();
}
