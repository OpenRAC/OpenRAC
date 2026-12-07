// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The keyboard layout (key_layout.h), read from SDL's keymap.
#include "platform/key_layout.h"

#include <array>
#include <atomic>
#include <cctype>

#include <SDL3/SDL.h>

namespace openrac::platform {
namespace {

// As many places as the port's key table (openrac/keys.h, OPENRAC_KEY_COUNT).
constexpr int kPlaces = 512;

// The layout's state, reached through `g_key_layout` by the free functions of key_layout.h.
//
// `places`: atomics, need no lock; refresh_key_layout writes them on the window's thread and
// key_layout_char reads them on the game's.
struct KeyLayout {
    // Each place's character, 0 for none.
    std::array<std::atomic<char>, kPlaces> places{};
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the free-function API
constinit KeyLayout g_key_layout;

}  // namespace

void refresh_key_layout() {
    // Ask SDL for each place's key on the current layout, unshifted.
    for (int usage = 1; usage < kPlaces; ++usage) {
        const SDL_Keycode key =
            SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(usage), SDL_KMOD_NONE, false);
        // A printing ASCII character, as a capital; anything else is not the layout's to name.
        const bool printing = key > 0x20 && key < 0x7F;
        const char c = printing ? static_cast<char>(std::toupper(static_cast<int>(key))) : '\0';

        g_key_layout.places[static_cast<std::size_t>(usage)].store(c, std::memory_order_relaxed);
    }
}

char key_layout_char(int usage) {
    // A usage outside the table has no character.
    if (usage <= 0 || usage >= kPlaces) {
        return '\0';
    }

    return g_key_layout.places[static_cast<std::size_t>(usage)].load(std::memory_order_relaxed);
}

}  // namespace openrac::platform
