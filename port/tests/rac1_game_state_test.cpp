// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins what Ratchet & Clank's read_game_state (game/rac1/game_state.cpp) takes from the game's
// memory before its refactor: the camera's axes, field of view and focal lengths with their
// ranges, the fog, the moby view and the walk of the moby table. The memory is made up here; the
// expected values follow from the offsets the function reads, and the moby counts are measured.

#include <cstdint>
#include <cstring>
#include <vector>

#include "game/common/profile.h"
#include "game/rac1/game_state.h"
#include "tests/check.h"

namespace {

using openrac::game::rac1::GameAddresses;

// The size of the console's main memory.
constexpr std::uint32_t kRam = 32u * 1024 * 1024;

// Writes `value` into `ram` at `address`, as the game would.
template <class T>
void put(std::vector<std::uint8_t>& ram, std::uint32_t address, T value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Writes three floats at `address`.
void vec(std::vector<std::uint8_t>& ram, std::uint32_t address, float x, float y, float z) {
    put(ram, address, x);
    put(ram, address + 4, y);
    put(ram, address + 8, z);
}

// The camera's axes, the moby view, the field of view inside its range, the focal lengths and
// the fog.
void test_camera_and_fog() {
    std::vector<std::uint8_t> ram(kRam);
    const GameAddresses& a = openrac::game::rac1::kRac1PalLevels[3];
    const std::uint32_t view = a.camera_position - 0x140;

    vec(ram, a.camera_position, 10.0f, 20.0f, 30.0f);
    vec(ram, a.camera_rows, 0.0f, 1.0f, 0.0f);
    vec(ram, a.camera_rows + 0x10, -1.0f, 0.0f, 0.0f);
    vec(ram, a.camera_rows + 0x20, 0.0f, 0.0f, 2.0f);
    put(ram, view + 0x08, 0.5f);
    put(ram, view + 0x18, 0.25f);
    put(ram, view + 0x28, -0.75f);
    put(ram, a.view_context + 0xA0, 0.125f);
    put(ram, a.moby_end + 0x10, std::int32_t{77});
    put(ram, a.view_context + 0xB0, 0.8f);
    put(ram, a.view_context + 0xB4, 0.6f);
    put(ram, a.view_context + 0xC0, 10.0f);
    put(ram, a.view_context + 0xD4, 20.0f);
    put(ram, a.view_context + 0x218, 100.0f);
    put(ram, a.view_context + 0x21C, 900.0f);
    put(ram, a.view_context + 0x228, 0.5f);
    put(ram, a.view_context + 0x22C, 0.25f);
    put(ram, a.view_context + 0x230, std::uint32_t{0x1FF});
    put(ram, a.view_context + 0x234, std::uint32_t{0});
    put(ram, a.view_context + 0x238, std::uint32_t{51});

    const openrac::host::GameState s = openrac::game::rac1::read_game_state(ram, a);

    CHECK(s.camera_position == (openrac::renderer::Vec3{10.0f, 20.0f, 30.0f}));
    CHECK(s.forward == (openrac::renderer::Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(s.left == (openrac::renderer::Vec3{-1.0f, 0.0f, 0.0f}));
    CHECK(s.up == (openrac::renderer::Vec3{0.0f, 0.0f, 2.0f}));
    CHECK(s.moby_view.has_value());
    CHECK(s.moby_view && s.moby_view->depth_axis[0] == 0.5f);
    CHECK(s.moby_view && s.moby_view->depth_axis[1] == 0.25f);
    CHECK(s.moby_view && s.moby_view->depth_axis[2] == -0.75f);
    CHECK(s.moby_view && s.moby_view->near_plane == 0.125f);
    CHECK(s.moby_view && s.moby_view->draw_cap == 77);
    CHECK(s.tan_half_fov_x == 0.8f && s.tan_half_fov_y == 0.6f);
    CHECK(s.focal_x == 320.0f && s.focal_y == 640.0f);
    CHECK(s.fog_near == 100.0f && s.fog_far == 900.0f);
    CHECK(s.fog_near_f == 0.5f && s.fog_far_f == 0.25f);
    CHECK(s.fog_colour[0] == 1.0f && s.fog_colour[1] == 0.0f && s.fog_colour[2] == 51 / 255.0f);
    CHECK(!s.camera_target);
    CHECK(s.mobys.empty() && s.nanotech_orbs.empty());
}

// A vertical tangent out of range comes from the horizontal one; a horizontal one out of range,
// or a focal length out of range, leaves the defaults.
void test_ranges() {
    std::vector<std::uint8_t> ram(kRam);
    const GameAddresses& a = openrac::game::rac1::kRac1PalLevels[3];
    const openrac::host::GameState defaults;

    put(ram, a.view_context + 0xB0, 0.5f);
    put(ram, a.view_context + 0xB4, 20.0f);
    put(ram, a.view_context + 0xC0, 0.25f);
    put(ram, a.view_context + 0xD4, 10.0f);

    const openrac::host::GameState s = openrac::game::rac1::read_game_state(ram, a);

    CHECK(s.tan_half_fov_x == 0.5f && s.tan_half_fov_y == 0.5f * a.vertical_factor);
    CHECK(s.focal_x == defaults.focal_x && s.focal_y == defaults.focal_y);

    put(ram, a.view_context + 0xB0, 0.01f);

    const openrac::host::GameState off = openrac::game::rac1::read_game_state(ram, a);

    CHECK(off.tan_half_fov_x == defaults.tan_half_fov_x);
    CHECK(off.tan_half_fov_y == defaults.tan_half_fov_y);
}

// The moby table: the word before the first pointer can start it earlier, records of state 0x80
// and over are left out, and a table that is not made of whole records gives no mobys.
void test_moby_table() {
    std::vector<std::uint8_t> ram(kRam);
    const GameAddresses& a = openrac::game::rac1::kRac1PalLevels[3];
    constexpr std::uint32_t kStart = 0x200000;
    constexpr std::uint32_t kFirst = kStart + 2 * 0x100;
    constexpr std::uint32_t kEnd = kStart + 6 * 0x100;

    put(ram, a.moby_first - 4, kStart);
    put(ram, a.moby_first, kFirst);
    put(ram, a.moby_end, kEnd);

    for (std::uint32_t m = kStart; m < kEnd; m += 0x100) {
        put(ram, m + 0x2C, 1.0f);
        vec(ram, m + 0x10, 1.0f, 2.0f, 3.0f);
    }

    put(ram, kStart + 0x100 + 0x20, std::uint8_t{0x80});
    put(ram, kStart + 0x400 + 0x20, std::uint8_t{0xFF});

    const openrac::host::GameState s = openrac::game::rac1::read_game_state(ram, a);

    CHECK(s.mobys.size() == 4);

    put(ram, a.moby_end, kEnd - 8);
    CHECK(openrac::game::rac1::read_game_state(ram, a).mobys.empty());

    // A start word that is not whole records before the first leaves the first where it is.
    put(ram, a.moby_end, kEnd);
    put(ram, a.moby_first - 4, kStart + 8);
    CHECK(openrac::game::rac1::read_game_state(ram, a).mobys.size() == 3);
}

}  // namespace

int main() {
    test_camera_and_fog();
    test_ranges();
    test_moby_table();
    return openrac::test::result();
}
