// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Modifier keys that SDL still holds after the system took their key-up (modifier_keys.h).

#include "platform/modifier_keys.h"

#include <array>
#include <cstddef>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace openrac::platform {

namespace {

// The keys a system shortcut can hold when it takes the keyboard away.
constexpr std::array kModifiers = {
    SDL_SCANCODE_LCTRL,
    SDL_SCANCODE_RCTRL,
    SDL_SCANCODE_LSHIFT,
    SDL_SCANCODE_RSHIFT,
    SDL_SCANCODE_LALT,
    SDL_SCANCODE_RALT,
    SDL_SCANCODE_LGUI,
    SDL_SCANCODE_RGUI,
};

}  // namespace

void drop_released_modifiers(std::span<bool> keys, SystemHolds system_holds) {
    // Each modifier SDL holds is checked with the system.
    for (const SDL_Scancode key : kModifiers) {
        const auto at = static_cast<std::size_t>(key);

        // Let go when SDL holds it and the system does not.
        if (at < keys.size() && keys[at] && !system_holds(key)) {
            keys[at] = false;
        }
    }
}

bool system_holds_key([[maybe_unused]] SDL_Scancode key) {
#if defined(_WIN32)
    // The Windows key code of each modifier; 0 for a key that is not one.
    int code = 0;

    switch (key) {
        case SDL_SCANCODE_LCTRL:
            code = VK_LCONTROL;
            break;
        case SDL_SCANCODE_RCTRL:
            code = VK_RCONTROL;
            break;
        case SDL_SCANCODE_LSHIFT:
            code = VK_LSHIFT;
            break;
        case SDL_SCANCODE_RSHIFT:
            code = VK_RSHIFT;
            break;
        case SDL_SCANCODE_LALT:
            code = VK_LMENU;
            break;
        case SDL_SCANCODE_RALT:
            code = VK_RMENU;
            break;
        case SDL_SCANCODE_LGUI:
            code = VK_LWIN;
            break;
        case SDL_SCANCODE_RGUI:
            code = VK_RWIN;
            break;
        // Not a modifier: SDL's state is trusted.
        default:
            return true;
    }

    // The high bit is set while the key is down.
    return (GetAsyncKeyState(code) & 0x8000) != 0;
#else
    return true;
#endif
}

}  // namespace openrac::platform
