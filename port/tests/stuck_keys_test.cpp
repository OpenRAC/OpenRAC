// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Modifier keys SDL still holds that the system has let go (platform/stuck_keys.h). Nothing holds a
// key while the test runs, so on Windows every modifier the table marks held is a stuck one.
#include <array>

#include <SDL3/SDL.h>

#include "platform/stuck_keys.h"
#include "tests/check.h"

namespace {

using openrac::platform::let_go_stuck_modifiers;

// Checks that a held modifier the system has up is let go on Windows, and that other keys and
// other platforms keep what SDL has.
void test_let_go() {
    std::array<bool, SDL_SCANCODE_COUNT> keys{};

    keys[SDL_SCANCODE_LALT] = true;
    keys[SDL_SCANCODE_RSHIFT] = true;
    keys[SDL_SCANCODE_W] = true;
    let_go_stuck_modifiers(keys.data(), keys.size());
#if defined(_WIN32) && !defined(OPENRAC_IOS)
    CHECK(!keys[SDL_SCANCODE_LALT]);
    CHECK(!keys[SDL_SCANCODE_RSHIFT]);
#else
    CHECK(keys[SDL_SCANCODE_LALT]);
    CHECK(keys[SDL_SCANCODE_RSHIFT]);
#endif
    // A key that is not a modifier is never touched.
    CHECK(keys[SDL_SCANCODE_W]);
}

// Checks that only the first `count` keys are read or changed.
void test_count() {
    std::array<bool, SDL_SCANCODE_COUNT> keys{};

    keys[SDL_SCANCODE_LALT] = true;
    let_go_stuck_modifiers(keys.data(), SDL_SCANCODE_LALT);
    CHECK(keys[SDL_SCANCODE_LALT]);
    let_go_stuck_modifiers(nullptr, 0);
}

}  // namespace

int main() {
    test_let_go();
    test_count();
    return openrac::test::result();
}
