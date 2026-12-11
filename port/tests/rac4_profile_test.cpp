// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins Deadlocked's profile (game/rac4-ntsc/profile.cpp) for its conventions refactor: it answers
// every game name with one instance, which sends its display list and otherwise gives the base's
// answers. The expected values are the profile's overrides and GameProfile's defaults.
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

// The queries it does not override keep GameProfile's answers.
void test_keeps_base_answers() {
    const openrac::host::GameProfile& profile = openrac::host::game_profile("rac4-ntsc");

    CHECK(profile.level_geometry_preparer() == nullptr);
    CHECK(profile.draw_buffer_block() == 0);
}

}  // namespace

int main() {
    test_sends_display_list();
    test_keeps_base_answers();
    return openrac::test::result();
}
