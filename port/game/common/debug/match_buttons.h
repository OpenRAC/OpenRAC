// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The three pad actions share a controller in all match modes. Skip occupied buttons.

#pragma once

#include <array>
#include <cstddef>

#include <SDL3/SDL_gamepad.h>

namespace openrac::frontend::match_buttons {

inline constexpr std::array quick{
    SDL_GAMEPAD_BUTTON_DPAD_UP,
    SDL_GAMEPAD_BUTTON_MISC1,
    SDL_GAMEPAD_BUTTON_TOUCHPAD,
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1
};
inline constexpr std::array ping{
    SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2,
    SDL_GAMEPAD_BUTTON_LEFT_PADDLE2,
    SDL_GAMEPAD_BUTTON_MISC3
};
inline constexpr std::array talk{
    SDL_GAMEPAD_BUTTON_MISC1,
    SDL_GAMEPAD_BUTTON_LEFT_PADDLE1,
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1,
    SDL_GAMEPAD_BUTTON_TOUCHPAD,
    SDL_GAMEPAD_BUTTON_MISC2,
    SDL_GAMEPAD_BUTTON_DPAD_DOWN
};

// Whether `button` is on the d-pad. A d-pad shortcut works alone in plain play (chat.cpp).
constexpr bool on_dpad(SDL_GamepadButton button) {
    return button == SDL_GAMEPAD_BUTTON_DPAD_UP || button == SDL_GAMEPAD_BUTTON_DPAD_DOWN
           || button == SDL_GAMEPAD_BUTTON_DPAD_LEFT || button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
}

// Every ping binding is disjoint. Each of the other two actions has a dedicated chord.
template <std::size_t N>
constexpr int step(
    const std::array<SDL_GamepadButton, N>& choices, int current, int by, SDL_GamepadButton occupied
) {
    const int count = static_cast<int>(N);
    int next = (current + by + count) % count;
    if (choices[static_cast<std::size_t>(next)] == occupied) {
        next = (next + (by < 0 ? -1 : 1) + count) % count;
    }
    return next;
}

// An older file can name one button twice. Keep talk working and use the quick chat chord.
constexpr int resolve(int chat, int voice) {
    return quick[static_cast<std::size_t>(chat)] == talk[static_cast<std::size_t>(voice)] ? 0
                                                                                          : chat;
}

}  // namespace openrac::frontend::match_buttons
