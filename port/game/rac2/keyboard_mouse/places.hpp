// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Where Going Commando is, as its keyboard and mouse sees it: the on-screen pad's context
// (game/rac2/host/touch.c) as one of the keyboard and mouse's contexts (kbm.hpp), the ship's
// layout and the mirrored levels' turn. Pure, for the tests.

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "game/rac2/keyboard_mouse/menus.hpp"

namespace kbm2 {

// The touch context's name ("foot", "menu", ...; null for none) as a context: the levels' play ones
// and the free camera (Select or R3 closes it, the stick moves it) are Play, the title and its
// menus Menu, the pause menu and the Galactic Map Menu, a vendor Vendor, a dialog Dialog, a
// minigame Menu (Circle tries again, Triangle quits), anything else (a scene, a movie, a load)
// Cutscene.
inline kbm::Context context_of(const char* touch) {
    const std::string_view c = touch != nullptr ? touch : "";

    // The levels' play contexts and the free camera all move Ratchet or the view: play keys.
    if (c == "foot" || c == "grind" || c == "swim" || c == "giant_clank" || c == "default"
        || c == "ship" || c == "look_around") {
        return kbm::Context::Play;
    }

    // The title, its menus, the pause menu, the map and a minigame take the menu keys.
    if (c == "front_end" || c == "menu" || c == "map" || c == "minigame") {
        return kbm::Context::Menu;
    }

    // The vendor's screen keeps the vendor's own key set (kbm.hpp's Context::Vendor).
    if (c == "vendor") {
        return kbm::Context::Vendor;
    }

    // A frozen game asking a question (quit?, a memory card message) is a dialog.
    if (c == "dialog") {
        return kbm::Context::Dialog;
    }

    return kbm::Context::Cutscene;
}

// Whether confirming presses Start as well: only on the title's own screens (its movie's "Press
// START", the logos), where Cross may not go on. Not in its menus, which show a list (three or
// more texts): there Start goes back, so a click or Enter would go in and back out at once.
inline bool confirm_presses_start(const char* touch, int list_texts) {
    return touch != nullptr && std::string_view(touch) == "front_end" && list_texts < 3;
}

// The ship fires with Square and fires missiles with Circle: there the fire key presses Square and
// the wrench key Circle, so the left click still fires.
inline bool is_ship(const char* touch) {
    return touch != nullptr && std::string_view(touch) == "ship";
}

// Returns the buttons `b` with Square and Circle swapped, for the ship (is_ship).
inline std::uint16_t ship_swap(std::uint16_t b) {
    const bool square = (b & kbm::kSquare) != 0;
    const bool circle = (b & kbm::kCircle) != 0;

    b = static_cast<std::uint16_t>(b & ~(kbm::kSquare | kbm::kCircle));
    return static_cast<std::uint16_t>(
        b | (square ? kbm::kCircle : 0) | (circle ? kbm::kSquare : 0)
    );
}

// The button icons' actions (kbm::prompt_actions), with the ship's swap: cells 1 and 3 are Square
// and Circle.
inline std::array<kbm::Action, 8> prompt_actions(const char* touch) {
    auto a = kbm::prompt_actions(context_of(touch), -1);

    // The ship swaps Square and Circle, so its icons swap too.
    if (is_ship(touch)) {
        std::swap(a[1], a[3]);
    }

    return a;
}

// Returns the mouse's sideways motion `dx` as the cameras take it. The Mirrored Levels cheat
// (`mirrored`) flips the picture but not the cameras' turn, so a mouse moved right would turn the
// view left on screen: the motion is turned around (seen in game code: cam_update_state flips the
// view's side row; the cameras' stick reads, as cam_aligned_update_from_input, never check it).
inline float screen_turn(float dx, bool mirrored) {
    return mirrored ? -dx : dx;
}

}  // namespace kbm2
