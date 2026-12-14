// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Modifier keys that SDL still holds after the system took their key-up. On Windows an Alt+Tab
// can swallow the key-up of Alt, Shift, Ctrl or Win: SDL then holds that key until it is pressed
// again, and a bind on it stays held.

#pragma once

#include <span>

#include <SDL3/SDL.h>

namespace openrac::platform {

// True when the system itself holds `key` down now.
using SystemHolds = bool (*)(SDL_Scancode key);

// Lets go of each modifier in `keys` (held, by scancode) that `system_holds` says is up. Other keys
// are left alone.
void drop_released_modifiers(std::span<bool> keys, SystemHolds system_holds);

// Asks the system whether it holds `key` down: GetAsyncKeyState on Windows. Elsewhere SDL's own
// state is right, so it answers true.
bool system_holds_key(SDL_Scancode key);

}  // namespace openrac::platform
