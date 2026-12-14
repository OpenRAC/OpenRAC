// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Modifiers SDL still holds after the system took their key-up (platform/modifier_keys.h).

#include <array>
#include <cstddef>
#include <initializer_list>

#include "platform/modifier_keys.h"
#include "tests/check.h"

namespace {

using openrac::platform::drop_released_modifiers;

// A system that holds only Right Shift.
bool only_right_shift(SDL_Scancode key) {
    return key == SDL_SCANCODE_RSHIFT;
}

// Returns every key up but those in `held`.
std::array<bool, 512> holding(std::initializer_list<SDL_Scancode> held) {
    std::array<bool, 512> keys{};

    // Each key in the list is down.
    for (const SDL_Scancode key : held) {
        keys[static_cast<std::size_t>(key)] = true;
    }

    return keys;
}

// Checks that a modifier the system has up is let go, and one it holds stays held.
void test_stale_modifier_let_go() {
    auto keys = holding({SDL_SCANCODE_LALT, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_LCTRL});

    drop_released_modifiers(keys, only_right_shift);
    CHECK(!keys[SDL_SCANCODE_LALT]);
    CHECK(!keys[SDL_SCANCODE_LCTRL]);
    CHECK(keys[SDL_SCANCODE_RSHIFT]);
}

// Checks that keys that are not modifiers are never touched.
void test_other_keys_kept() {
    auto keys = holding({SDL_SCANCODE_W, SDL_SCANCODE_SPACE});

    drop_released_modifiers(keys, only_right_shift);
    CHECK(keys[SDL_SCANCODE_W]);
    CHECK(keys[SDL_SCANCODE_SPACE]);
}

// Checks that a short key list (fewer keys than the modifiers' scancodes) is read safely.
void test_short_list() {
    std::array<bool, 8> keys{};

    keys.fill(true);
    drop_released_modifiers(keys, only_right_shift);
    CHECK(keys[0] && keys[7]);
}

}  // namespace

int main() {
    test_stale_modifier_let_go();
    test_other_keys_kept();
    test_short_list();
    return openrac::test::result();
}
