// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Where Up Your Arsenal is, as its keyboard and mouse sees it: the on-screen pad's context
// (game/rac3-pal/host/touch.c) as one of the keyboard and mouse's contexts (kbm.hpp), and where
// the weapon keys count. Pure, for the tests.

#pragma once

#include <string_view>

#include "game/common/keyboard_mouse/kbm.hpp"

namespace kbm3 {

// The touch context's name ("foot", "menu", ...; null for none) as a context: everything that
// moves the hero, a vehicle or the view is Play (the Hacker's puzzle too: the left stick turns it
// and Cross shoots), the title and the pause menu Menu, a vendor Vendor, a dialog Dialog, anything
// else (a scene, a movie, a load) Cutscene.
inline kbm::Context context_of(const char* touch) {
    return kbm::touch_context(
        touch,
        {"foot",
         "foot_strafe",
         "swim",
         "grind",
         "default",
         "clank",
         "giant_clank",
         "disguise",
         "vidcomic",
         "turboslider",
         "hovership",
         "gunner",
         "turret",
         "look_around",
         "hacker"},
        {"front_end", "menu", "map"}
    );
}

// Whether Ratchet is on foot (third person, lock-strafe or first person): where the weapon keys
// take an item.
inline bool on_foot(const char* touch) {
    const std::string_view c = touch != nullptr ? touch : "";

    return c == "foot" || c == "foot_strafe";
}

}  // namespace kbm3
