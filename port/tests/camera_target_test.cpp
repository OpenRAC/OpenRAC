// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The rac1 profile's camera target and level hooks (game/rac1/game_state.h, game/common/profile.h):
// the point the camera follows, read through the camera record in a fake RAM, the NTSC-only level
// geometry preparer and the moby class that floats on water. The expected values are the ones the
// test writes into its fake RAM, and the class ids the profile names.
#include <cstring>
#include <limits>
#include <vector>

#include "game/common/profile.h"
#include "game/rac1/game_state.h"
#include "polaris/features/scene/level.h"
#include "tests/check.h"

namespace {

// Writes `value` into the fake RAM at the guest `address`.
template <class T>
void put(std::vector<std::uint8_t>& ram, std::uint32_t address, T value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Checks that the camera target is read through the camera record for one set of addresses, and is
// absent for any record, saved point or value that does not hold a target.
void test_focus(const openrac::game::rac1::GameAddresses& addresses) {
    using namespace openrac;
    // The guest's 32 MiB of RAM.
    std::vector<std::uint8_t> ram(std::size_t{32} * 1024 * 1024);
    // Where the test puts the camera record and the point it saves.
    constexpr std::uint32_t kRecord = 0x200000;
    constexpr std::uint32_t kSaved = 0x201000;

    const auto read = [&] {
        return game::rac1::read_game_state(ram, addresses);
    };
    CHECK(!read().camera_target);
    put(ram, addresses.camera_position + 0x40, kRecord);
    put(ram, kRecord + 0x70, kSaved);
    put(ram, kSaved + 0x40, 1.f);
    put(ram, kSaved + 0x44, 2.f);
    put(ram, kSaved + 0x48, 3.f);
    const auto focus = read();

    CHECK(focus.camera_target && *focus.camera_target == renderer::Vec3({1, 2, 3}));
    CHECK(focus.camera_target_id == (std::uint64_t(kRecord) << 32 | kSaved));
    // Moving/orbiting the eye must not be mistaken for movement of its tracking target.
    put(ram, addresses.camera_position, 100.f);
    put(ram, addresses.camera_position + 8, 200.f);
    CHECK(read().camera_target == focus.camera_target);
    put(ram, kSaved + 0x48, 3.1f);
    const auto raised = read();

    CHECK(raised.camera_target && (*raised.camera_target)[2] == 3.1f);
    put(ram, kRecord + 0x86, std::int16_t{6});
    CHECK(!read().camera_target);  // Other camera records do not own the follow layout.
    put(ram, kRecord + 0x86, std::int16_t{0});
    put(ram, kSaved + 0x40, std::numeric_limits<float>::quiet_NaN());
    CHECK(!read().camera_target);
    put(ram, kRecord + 0x70, std::uint32_t{0x1ffffff0});
    CHECK(!read().camera_target);
    put(ram, addresses.camera_position + 0x40, std::uint32_t{0x1ffffff0});
    CHECK(!read().camera_target);
}

// Checks the level geometry preparer and the moby class that floats on water of one rac1 `version`.
void test_profile(const char* version) {
    const auto& profile = openrac::host::game_profile(version);

    CHECK(bool(profile.level_geometry_preparer()) == (std::string_view(version) == "rac1-ntsc"));

    // The preparer must leave a level with no replacement meshes unchanged.
    if (const auto prepare = profile.level_geometry_preparer()) {
        openrac::scene::LevelData level;

        level.game = "rac1";
        // Missing and truncated replacement meshes retain their original geometry.
        prepare(level);
        level.moby_classes[530] = {1, false};
        prepare(level);
        level.models.resize(2);
        level.models[1].primitives.push_back({0, 12306, 0});
        prepare(level);
        CHECK(level.vertices.empty() && level.indices.empty() && level.materials.empty());
    }

    CHECK(profile.floats_on_water(695));
    CHECK(!profile.floats_on_water(0));
    CHECK(!profile.floats_on_water(694));
    CHECK(!profile.floats_on_water(696));
}

// The rac1 levels each version has camera addresses for.
constexpr int kLevels = 19;

// Checks the camera target with the addresses of both versions and of each of their levels.
void test_focus_in_every_level() {
    test_focus(openrac::game::rac1::kRac1Ntsc);
    test_focus(openrac::game::rac1::kRac1Pal);

    // Each level of either version has its own camera addresses, and all must read the target.
    for (int level = 0; level < kLevels; ++level) {
        test_focus(openrac::game::rac1::kRac1NtscLevels[level]);
        test_focus(openrac::game::rac1::kRac1PalLevels[level]);
    }
}

}  // namespace

int main() {
    // Both rac1 versions share the camera and water rules; only NTSC prepares level geometry.
    for (const auto* const version : {"rac1-pal", "rac1-ntsc"}) {
        test_profile(version);
    }

    test_focus_in_every_level();

    return openrac::test::result();
}
