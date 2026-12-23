// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A shortcut's keys as the controls file writes them (platform/shortcut_keys.h): read, written
// back, and matched against key presses with their modifiers.
// The key names are the controls file's own and SDL's older names.
#include <string>
#include <vector>

#include "game/common/debug/match_buttons.h"
#include "platform/shortcut_keys.h"
#include "tests/check.h"

namespace {

using openrac::platform::parse_shortcut;
using openrac::platform::shortcut_hit;
using openrac::platform::shortcut_text;
using openrac::platform::ShortcutKey;

// Returns a key press of `key` with the modifiers `mod` held.
SDL_KeyboardEvent press(SDL_Scancode key, SDL_Keymod mod = SDL_KMOD_NONE) {
    SDL_KeyboardEvent e{};

    e.scancode = key;
    e.mod = mod;
    e.down = true;

    return e;
}

// Checks that a shortcut text reads into keys and writes back the same, and drops unknown names.
void test_read_and_write() {
    const std::vector<ShortcutKey> keys = parse_shortcut("F11,Alt+Enter");

    CHECK(keys.size() == 2);
    CHECK(keys[0].key == SDL_SCANCODE_F11 && !keys[0].alt);
    CHECK(keys[1].key == SDL_SCANCODE_RETURN && keys[1].alt && !keys[1].ctrl);
    CHECK(shortcut_text(keys) == "F11,Alt+Enter");
    CHECK(shortcut_text(parse_shortcut("Ctrl+Shift+KeyP")) == "Ctrl+Shift+KeyP");
    // Nothing bound, and names no table has.
    CHECK(parse_shortcut("").empty());
    CHECK(parse_shortcut("NotAKey").empty());
    CHECK(parse_shortcut(" F12 , NotAKey ").size() == 1);
    // The settings file's older texture pack key: SDL's names.
    const std::vector<ShortcutKey> old = parse_shortcut("Ctrl+Return");

    CHECK(old.size() == 1 && old[0].key == SDL_SCANCODE_RETURN && old[0].ctrl);
}

// Checks that a shortcut matches a press only with exactly its own modifiers held.
void test_hit() {
    const std::vector<ShortcutKey> record = parse_shortcut("Ctrl+F3");
    const std::vector<ShortcutKey> stats = parse_shortcut("F3");

    CHECK(shortcut_hit(record, press(SDL_SCANCODE_F3, SDL_KMOD_LCTRL)));
    CHECK(!shortcut_hit(record, press(SDL_SCANCODE_F3)));
    CHECK(shortcut_hit(stats, press(SDL_SCANCODE_F3)));
    CHECK(!shortcut_hit(stats, press(SDL_SCANCODE_F3, SDL_KMOD_RCTRL)));
    CHECK(!shortcut_hit({}, press(SDL_SCANCODE_F3)));
}

// Checks that a shortcut's menu label joins its keys with "or", and an empty one reads "None".
void test_label() {
    CHECK(openrac::platform::shortcut_label({}) == "None");
    CHECK(openrac::platform::shortcut_label(parse_shortcut("Ctrl+F3,F12")) == "Ctrl+F3 or F12");
}

// Try all 96 stored triples and both directions of both selectors.
void test_match_buttons() {
    namespace b = openrac::frontend::match_buttons;
    CHECK(b::quick[0] == SDL_GAMEPAD_BUTTON_DPAD_UP);
    CHECK(b::ping[0] == SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    CHECK(b::talk.back() == SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    for (int q = 0; q < 4; ++q) {
        for (int t = 0; t < 6; ++t) {
            const int active = b::resolve(q, t);
            const auto chat = b::quick[static_cast<std::size_t>(active)];
            const auto voice = b::talk[static_cast<std::size_t>(t)];
            for (auto marker : b::ping) {
                CHECK(chat != voice && chat != marker && voice != marker);
                for (int by : {-1, 1}) {
                    const auto next = b::step(b::quick, active, by, voice);
                    const auto talk = b::step(b::talk, t, by, chat);
                    CHECK(b::resolve(next, t) == next && b::resolve(active, talk) == active);
                }
            }
        }
    }
    constexpr std::array names = {"Enter", "KeyT", "KeyY", "KeyB", "KeyG"};
    constexpr std::array keys =
        {SDL_SCANCODE_RETURN, SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_B, SDL_SCANCODE_G};
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto binding = parse_shortcut(names[i]);
        CHECK(binding.size() == 1);
        for (std::size_t j = 0; j < keys.size(); ++j) {
            CHECK(shortcut_hit(binding, press(keys[j])) == (i == j));
        }
    }
}

}  // namespace

int main() {
    test_read_and_write();
    test_hit();
    test_label();
    test_match_buttons();
    return openrac::test::result();
}
