// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What opens the menu (debug/overlay.h): the key and the controller button the player picked, and
// the menu's opening and closing by them. The menu itself is debug/menu_window.cpp on a desktop and
// debug/drawer.cpp on a touch screen.

#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "debug/menu_ui.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "frontend/shortcuts.h"
#include "platform/input.h"
#include "polaris/assets/textures/texture_pack.h"
#include "settings.h"

namespace openrac::frontend::debug_overlay {

// Everywhere the drawer is not: Windows, Linux and macOS (whose own menu bar keeps its few items,
// platform/macos_app.mm).
bool menu_window_possible() {
    return !drawer_possible();
}

// A menu item presses the shortcut the port already answers, as the macOS menus do, whatever
// key the player gave it (none too).
void press(shortcuts::Id id) {
    SDL_Event event;

    SDL_zero(event);
    shortcuts::as_press(id, event.key);
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.down = true;
    SDL_PushEvent(&event);
    event.type = SDL_EVENT_KEY_UP;
    event.key.down = false;
    SDL_PushEvent(&event);
}

SDL_Scancode menu_bar_scancode() {
    const std::string& name = settings::get().menu_bar_key;

    // The setting's "Alt" is no SDL name; it stands for either Alt key.
    const SDL_Scancode key =
        name == "Alt" ? SDL_SCANCODE_LALT : SDL_GetScancodeFromName(name.c_str());

    // Alt is UNKNOWN: it counts only pressed by itself, which the caller checks apart.
    if (key == SDL_SCANCODE_LALT || key == SDL_SCANCODE_RALT) {
        return SDL_SCANCODE_UNKNOWN;
    }

    // A name SDL does not know: the default, the key under Escape.
    return key == SDL_SCANCODE_UNKNOWN ? SDL_SCANCODE_GRAVE : key;
}

std::string menu_bar_key_label() {
    const SDL_Scancode key = menu_bar_scancode();

    // UNKNOWN is how menu_bar_scancode says Alt.
    if (key == SDL_SCANCODE_UNKNOWN) {
        return "Alt";
    }

    // What the key prints on the player's own layout, else its place's name.
    const char* name = SDL_GetKeyName(SDL_GetKeyFromScancode(key, SDL_KMOD_NONE, false));

    // SDL gives an empty name for a key with no printed form.
    return name != nullptr && *name != '\0' ? std::string(name)
                                            : std::string(SDL_GetScancodeName(key));
}

SDL_GamepadButton menu_bar_button() {
    const std::string& name = settings::get().menu_bar_button;

    // "none" turns the button off; a name SDL does not know is INVALID too, which is the chord.
    return name == "none" ? SDL_GAMEPAD_BUTTON_INVALID
                          : SDL_GetGamepadButtonFromString(name.c_str());
}

// "start+back", the default, and any name SDL does not know.
bool menu_bar_chord() {
    return settings::get().menu_bar_button != "none"
           && menu_bar_button() == SDL_GAMEPAD_BUTTON_INVALID;
}

std::string menu_bar_button_label() {
    // The chord is Start and Back, labelled with the PlayStation pad's names.
    if (menu_bar_chord()) {
        return "Start+Select";
    }

    // Most buttons go by SDL's name; a few by the name players know them by.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default stands for every button SDL names
    switch (const SDL_GamepadButton button = menu_bar_button()) {
        // Only "none" reaches here, since the chord was taken above.
        case SDL_GAMEPAD_BUTTON_INVALID:
            return "none";
        // The back buttons by the names on Valve's pads (the Steam Controller, the Steam Deck).
        case SDL_GAMEPAD_BUTTON_LEFT_STICK:  // the left stick pressed, by the PlayStation name
            return "L3";
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK:  // the right stick pressed
            return "R3";
        case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1:  // upper right back button
            return "R4";
        case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1:  // upper left back button
            return "L4";
        case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2:  // lower right back button
            return "R5";
        case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2:  // lower left back button
            return "L5";
        // Any other button by SDL's own name; "?" when SDL has none.
        default: {
            const char* name = SDL_GetGamepadStringForButton(button);
            return name != nullptr ? std::string(name) : std::string("?");
        }
    }
}

void toggle_texture_pack() {
    namespace pack = renderer::texture_pack;

    // With no pack loaded there is nothing to show or hide.
    if (!pack::has_pictures()) {
        notify({.id = "texture_pack", .title = "No texture pack is in use"});
        return;
    }

    // The notice stays up 3 seconds.
    pack::set_shown(!pack::shown());
    notify({
        .id = "texture_pack",
        .title = pack::shown() ? "Texture pack shown" : "Texture pack hidden",
        .text = "World textures change at the next level.",
        .keys = {shortcuts::label(shortcuts::Id::TexturePack)},
        .seconds = 3.0,
    });
}

std::string menu_key_label() {
    return menu_bar_key_label();
}

void toggle_menu() {
    set_menu(!s.menu_open);
}

void menu_pad_chord() {
    platform::Input* input = frontend::input();

    // No input yet (still starting): nothing to watch.
    if (input == nullptr) {
        return;
    }

    input->set_menu_chord(menu_bar_chord());

    // The chord only opens the menu, and not while the window is unfocused, the pad is locked or
    // a control is being bound.
    if (input->take_menu_chord() && !s.menu_open && SDL_GetKeyboardFocus() != nullptr
        && !s.pad_locked && !controls_capturing()) {
        s.menu_motion.pad = true;
        toggle_menu();
    }
}

}  // namespace openrac::frontend::debug_overlay
