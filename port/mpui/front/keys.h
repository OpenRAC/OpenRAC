// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menus' keys on a keyboard: which press each one is, and the name a prompt gives it. One table
// has both, so a prompt never names a key that does something else. They are the menus' own, apart
// from the keys a player binds for play.

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "mpui/front/input.h"

namespace openrac::mpui::front {

struct MenuKey {
    int usage;  // The key's number in the USB HID keyboard table.
    Press press;
    const char* name;  // As a prompt prints it, in English. "" for a second key of the same press.
};

inline constexpr std::array<MenuKey, 27> kMenuKeys{{
    {0x28, PRESS_ACCEPT, "Enter"},
    {0x58, PRESS_ACCEPT, ""},  // The number pad's Enter.
    {0x2C, PRESS_ACCEPT, ""},  // Space.
    {0x29, PRESS_BACK, "Esc"},
    {0x2A, PRESS_BACK, ""},  // Backspace.
    {0x09, PRESS_SQUARE, "F"},
    {0x15, PRESS_CIRCLE, "R"},
    {0x14, PRESS_L1, "Q"},
    {0x08, PRESS_R1, "E"},
    {0x19, PRESS_L2, "V"},
    {0x06, PRESS_R2, "C"},
    {0x0A, PRESS_START, "G"},
    {0x0C, PRESS_SELECT, "I"},
    {0x17, PRESS_CHAT, "T"},
    {0x52, PRESS_UP, "Up"},
    {0x51, PRESS_DOWN, "Down"},
    {0x50, PRESS_LEFT, "Left"},
    {0x4F, PRESS_RIGHT, "Right"},
    {0x1A, PRESS_UP, ""},     // W.
    {0x16, PRESS_DOWN, ""},   // S.
    {0x04, PRESS_LEFT, ""},   // A.
    {0x07, PRESS_RIGHT, ""},  // D.
    {0x2B, PRESS_NEXT, "Tab"},
    {0x4B, PRESS_PAGE_UP, "Page Up"},
    {0x4E, PRESS_PAGE_DOWN, "Page Down"},
    {0x4A, PRESS_HOME, "Home"},
    {0x4D, PRESS_END, "End"},
}};

// Returns the press of the key `usage`, 0 for a key the menus do not use.
constexpr std::uint32_t key_press(int usage) {
    for (const MenuKey& key : kMenuKeys) {
        if (key.usage == usage) {
            return key.press;
        }
    }

    return 0;
}

// Returns the English name of the key that makes `press`, "" when none does.
constexpr const char* key_name(std::uint32_t press) {
    for (const MenuKey& key : kMenuKeys) {
        if (key.press == press && key.name[0] != 0) {
            return key.name;
        }
    }

    return "";
}

}  // namespace openrac::mpui::front
