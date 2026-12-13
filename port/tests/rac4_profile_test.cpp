// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins Deadlocked's profile (game/rac4-ntsc/profile.cpp): it answers every game name with one
// instance, which sends its display list, says how Deadlocked's levels and mobys are laid out, and
// reads the level's shadow, light and occlusion globals only while a level program is loaded. The
// expected values are the profile's overrides and GameProfile's defaults.
#include <cstdint>
#include <string_view>

#include "game/common/profile.h"
#include "tests/check.h"

namespace {

// The level loaded (-1 outside a level program) and whether the loading screen's flight runs,
// which a test sets before each read.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by the C entry points below, which carry no user pointer (11.4)
int g_overlay = -1;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by the C entry points below, which carry no user pointer (11.4)
int g_loading = 0;

}  // namespace

// The runtime's program and level-to-level tables and render.c's loading flag, as the test sets
// them: the level loaded, a relocation that moves level 0's globals by a known amount when another
// level is loaded, and the flight.
//
// Returns the level the test loaded.
extern "C" int openrac_guest_overlay(void) {
    return g_overlay;
}

// Returns `address` as is for the loaded level, and 0x100 further for any other.
extern "C" std::uint32_t openrac_relocate_level_data(int from, std::uint32_t address) {
    return g_overlay == from ? address : address + 0x100;
}

// Returns whether the test runs the loading screen's flight.
extern "C" int rac4_loading_active(void) {
    return g_loading;
}

namespace {

// Every name gets the same profile, and it sends its display list.
void test_sends_display_list() {
    const openrac::host::GameProfile& profile = openrac::host::game_profile("rac4-ntsc");

    CHECK(profile.sends_display_list());
    CHECK(&openrac::host::game_profile("") == &profile);
}

// Deadlocked's layout: level 0 is the menus, 97 the loading world, and its draw buffer block; the
// queries it does not override keep GameProfile's answers.
void test_layout() {
    const openrac::host::GameProfile& profile = openrac::host::game_profile("rac4-ntsc");

    CHECK(profile.has_levels() && !profile.has_title_world());
    CHECK(profile.level_is_menus(0) && !profile.level_is_menus(1));
    CHECK(profile.loading_world() == 97);
    CHECK(profile.draw_buffer_block() == 0x1E80u);
    CHECK(profile.level_geometry_preparer() == nullptr);
}

// Outside a level program there is no shadow, light or occlusion table; in one they are level 0's
// globals relocated to the level loaded, and the loading flight lights with the boot program's bank.
void test_level_tables() {
    const openrac::host::GameProfile& profile = openrac::host::game_profile("rac4-ntsc");

    g_overlay = -1;
    CHECK(profile.shadow_directions() == 0u);
    CHECK(profile.light_bank() == 0u);
    CHECK(profile.occlusion_mask() == 0u);

    g_overlay = 0;
    CHECK(profile.shadow_directions() == 0x00248380u);
    CHECK(profile.light_bank() == 0x00245080u);
    CHECK(profile.occlusion_mask() == 0x0023FC80u);

    g_overlay = 3;
    CHECK(profile.shadow_directions() == 0x00248480u);
    CHECK(profile.light_bank() == 0x00245180u);

    g_loading = 1;
    CHECK(profile.light_bank() == 0x0023F480u);
    g_loading = 0;
    g_overlay = -1;
}

}  // namespace

int main() {
    test_sends_display_list();
    test_layout();
    test_level_tables();
    return openrac::test::result();
}
