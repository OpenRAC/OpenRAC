// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The online front end's icons: drawings of our own, in one style, kept as SVG and drawn once into
// a sheet of coverage values. The game's 2D layer prints from the sheet as it prints a glyph, so an
// icon is sharp at any size and takes any colour.

#pragma once

#include <cstdint>
#include <vector>

#include "mpui/front/geometry.h"

namespace openrac::mpui::front {

// Every icon, in the sheet's order.
enum class Icon : std::uint8_t {
    NONE,
    COMPUTER,        // Windows, Linux, macOS.
    PHONE,           // Android.
    HANDHELD,        // A handheld computer.
    UNKNOWN_DEVICE,  // Another platform.
    HIDDEN,          // The player hides their card.
    PAD,
    KEYBOARD,  // Keyboard and mouse.
    TOUCH,
    LOCK,
    STAR,
    STAR_EMPTY,
    CROWN,   // The host, a head admin.
    SHIELD,  // An admin, a trusted game.
    TALKING,
    MICROPHONE,
    MICROPHONE_OFF,
    SPEAKER,
    SPEAKER_OFF,
    FRIEND,
    FRIEND_ADD,
    PEOPLE,  // A clan, players.
    CHECK,
    CLOSE,
    CHAT,
    MAIL,
    CLOCK,
    MAP,
    TROPHY,
    REFRESH,
    SEARCH,
    GEAR,
    GLOBE,
    WARNING,
    INFO,
    FLAG,
    TARGET,
    LEFT,
    RIGHT,
    UP,
    DOWN,
    PLAY,
    EYE,
    BLOCK,
    PIN,
    BOLT,
    VEHICLE,
    HOURGLASS,
    LINK,
    PENCIL,
    EXIT,
    PLUS,
    SEND,
    SHIFT,
    BACKSPACE,
    CROSS_BUTTON,  // The pad's four shapes, for the prompts.
    CIRCLE_BUTTON,
    TRIANGLE_BUTTON,
    SQUARE_BUTTON,
    MOUSE_LEFT,
    COUNT
};

// The sheet: a square of 8-bit coverage, eight icons across and eight down.
inline constexpr int kIconCell = 64;
inline constexpr int kIconsAcross = 8;
inline constexpr int kIconSheet = kIconCell * kIconsAcross;

// Draws the sheet, kIconSheet pixels square, top row first. An icon that cannot be drawn is blank.
std::vector<std::uint8_t> draw_icon_sheet();

// Returns the pixels of `icon` on the sheet.
Area icon_cell(Icon icon);

}  // namespace openrac::mpui::front
