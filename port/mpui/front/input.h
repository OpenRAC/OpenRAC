// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the player did since the last frame, as the online front end reads it: menu presses from the
// pad or the keyboard, the mouse or a finger as one pointer, and typed text.

#pragma once

#include <cstdint>
#include <string>

#include "mpui/front/geometry.h"

namespace openrac::mpui::front {

// A menu press, one bit each. The pad's buttons keep the places the game's menus give them: Cross
// chooses, Triangle goes back, Square and Circle run a screen's two extra commands.
enum Press : std::uint32_t {
    PRESS_UP = 1u << 0,
    PRESS_DOWN = 1u << 1,
    PRESS_LEFT = 1u << 2,
    PRESS_RIGHT = 1u << 3,
    PRESS_ACCEPT = 1u << 4,
    PRESS_BACK = 1u << 5,
    PRESS_SQUARE = 1u << 6,
    PRESS_CIRCLE = 1u << 7,
    PRESS_L1 = 1u << 8,
    PRESS_R1 = 1u << 9,
    PRESS_L2 = 1u << 10,
    PRESS_R2 = 1u << 11,
    PRESS_START = 1u << 12,
    PRESS_SELECT = 1u << 13,
    PRESS_PAGE_UP = 1u << 14,
    PRESS_PAGE_DOWN = 1u << 15,
    PRESS_HOME = 1u << 16,
    PRESS_END = 1u << 17,
    PRESS_NEXT = 1u << 18,      // Tab.
    PRESS_PREVIOUS = 1u << 19,  // Shift and Tab.
    PRESS_CHAT = 1u << 20,      // The player's chat key.
};

// An editing key, one bit each, for a text field.
enum EditKey : std::uint32_t {
    EDIT_LEFT = 1u << 0,
    EDIT_RIGHT = 1u << 1,
    EDIT_HOME = 1u << 2,
    EDIT_END = 1u << 3,
    EDIT_BACKSPACE = 1u << 4,
    EDIT_DELETE = 1u << 5,
    EDIT_ENTER = 1u << 6,
    EDIT_ESCAPE = 1u << 7,
    EDIT_ALL = 1u << 8,
    EDIT_COPY = 1u << 9,
    EDIT_CUT = 1u << 10,
};

// The device used last: it decides which prompts a screen shows.
enum class Device : std::uint8_t {
    PLAYSTATION,
    XBOX,
    KEYBOARD,
    TOUCH,
};

// One frame's input.
struct Input {
    float seconds = 1.0f / 60.0f;  // Since the last frame.
    Device device = Device::PLAYSTATION;

    std::uint32_t presses = 0;  // Press bits, with the menus' auto-repeat.
    std::uint32_t held = 0;     // Press bits down now.

    bool has_pointer = false;       // A mouse over the window, or a finger on it.
    bool touch = false;             // The pointer is a finger.
    bool pointer_moved = false;     // It moved this frame.
    bool pointer_down = false;      // Its button is down now.
    bool pointer_pressed = false;   // It went down this frame.
    bool pointer_released = false;  // It came up this frame.
    Point pointer;                  // Where it is.
    float wheel = 0.0f;             // Rows turned this frame, positive away from the player.

    std::string typed;          // Text typed or pasted this frame, UTF-8.
    std::uint32_t edits = 0;    // EditKey bits.
    bool extend = false;        // Shift is down: a move selects.
    bool has_keyboard = false;  // A keyboard can type: a field needs no on-screen keys.
};

}  // namespace openrac::mpui::front
