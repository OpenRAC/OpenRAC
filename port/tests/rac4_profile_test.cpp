// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins Deadlocked's profile (game/rac4-ntsc/profile.cpp): it answers every game name with one
// instance, which sends its display list, says how Deadlocked lays out its draw buffer and its
// worlds, and reads the main program's shadow, light and occlusion globals. The expected values
// are the profile's overrides and GameProfile's defaults.
#include <string_view>

#include "game/common/profile.h"
#include "tests/check.h"

namespace {

// Every name gets the same profile, and it sends its display list.
void test_sends_display_list() {
    const openrac::host::GameProfile& profile = openrac::host::game_profile("rac4-ntsc");

    CHECK(profile.sends_display_list());
    CHECK(&openrac::host::game_profile("") == &profile);
}

// Deadlocked's draw buffer block, no title world and the main program's globals; the queries it
// does not override keep GameProfile's answers.
void test_layout() {
    const openrac::host::GameProfile& profile = openrac::host::game_profile("rac4-ntsc");

    CHECK(profile.draw_buffer_block() == 0x1E80u);
    CHECK(!profile.has_title_world());
    CHECK(profile.occlusion_mask() == 0x0023A880u);
    CHECK(profile.light_bank() == 0x0023F480u);
    CHECK(profile.shadow_directions() == 0x00242780u);
    CHECK(profile.level_geometry_preparer() == nullptr);
}

}  // namespace

int main() {
    test_sends_display_list();
    test_layout();
    return openrac::test::result();
}
