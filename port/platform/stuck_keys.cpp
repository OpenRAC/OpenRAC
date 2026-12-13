// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The stuck-modifier check that stuck_keys.h declares.
#include "platform/stuck_keys.h"

#include <SDL3/SDL.h>

#if defined(_WIN32) && !defined(OPENRAC_IOS)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace openrac::platform {

#if defined(_WIN32) && !defined(OPENRAC_IOS)

void let_go_stuck_modifiers(bool* keys, std::size_t count) {
    struct Modifier {
        SDL_Scancode scancode;
        int virtual_key;
    };

    static constexpr Modifier kModifiers[] = {
        {SDL_SCANCODE_LCTRL, VK_LCONTROL},
        {SDL_SCANCODE_LSHIFT, VK_LSHIFT},
        {SDL_SCANCODE_LALT, VK_LMENU},
        {SDL_SCANCODE_LGUI, VK_LWIN},
        {SDL_SCANCODE_RCTRL, VK_RCONTROL},
        {SDL_SCANCODE_RSHIFT, VK_RSHIFT},
        {SDL_SCANCODE_RALT, VK_RMENU},
        {SDL_SCANCODE_RGUI, VK_RWIN},
    };

    // Each modifier, left and right.
    for (const Modifier& m : kModifiers) {
        const auto k = static_cast<std::size_t>(m.scancode);

        // Held as SDL has it, but up as the system has it now: its key-up never came.
        if (k < count && keys[k] && (GetAsyncKeyState(m.virtual_key) & 0x8000) == 0) {
            keys[k] = false;
        }
    }
}

#else

void let_go_stuck_modifiers(bool*, std::size_t) {}

#endif

}  // namespace openrac::platform
