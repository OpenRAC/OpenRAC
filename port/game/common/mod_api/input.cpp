// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "input": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "button_labels.h"
#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

const openrac_input* api_input(void) {
    // What a mod reads when the host has no input to report: all zero but the size.
    static const openrac_input none = [] {
        openrac_input i{};
        i.size = sizeof(openrac_input);
        return i;
    }();
    const openrac_input* in =
        g_host != nullptr && g_host->input != nullptr ? g_host->input() : nullptr;

    // The host's own when it has it, else the empty one: never null for the mod.
    return in != nullptr ? in : &none;
}

int api_take_input(openrac_mod* mod, uint32_t devices) {
    // Taken only during the mod's own load.
    if (mod == nullptr || mod != g_loading) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    // Only the keyboard and the mouse can be taken; other bits are dropped.
    devices &= OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE;

    // A host without the call keeps its keys; the mod still reads the input.
    if (devices != 0 && g_host != nullptr && g_host->take_input != nullptr) {
        g_host->take_input(devices);
    }

    // Losing the port's keys surprises a player, so the log says which mod took them.
    if ((devices & OPENRAC_INPUT_KEYBOARD) != 0) {
        log::info(
            "mod {} takes the keyboard: the port's own keys no longer press pad 0's buttons",
            mod->id
        );
    }

    return OPENRAC_HOOK_OK;
}

void api_capture_mouse(openrac_mod* mod, int capture) {
    // Any mod may capture the mouse, so the asking mod is not read.
    (void)mod;

    // A host without a window has no mouse to capture.
    if (g_host != nullptr && g_host->capture_mouse != nullptr) {
        g_host->capture_mouse(capture != 0);
    }
}

// Interface 1.31: a button's label for the device in use (button_labels.h).
int api_button_label(openrac_mod*, std::uint32_t button, char* out, std::uint32_t size) {
    return button_labels::label_into(button, out, size);
}

// Interface 1.37: a mod's motor values for a pad (Host::motors), played with the game's own.
int api_set_motors(openrac_mod* mod, int port, int small_motor, int large_motor) {
    // The game's two pad ports (on_pad's), libvib's small motor off or on, its large 0 to 255.
    // The game's thread only: the window's input reads the values without a lock.
    constexpr int kPorts = 2;

    // A pad port the game has, the small motor 0 or 1, the large 0 to 255, and a host with motors.
    if (mod == nullptr || port < 0 || port >= kPorts || (small_motor != 0 && small_motor != 1)
        || large_motor < 0 || large_motor > 255 || g_host == nullptr || g_host->motors == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    {
        // From now on the mod drives motors: the menu shows the player's vibration settings.
        const std::lock_guard<std::mutex> lock(g_motor_mods_lock);

        // Each mod is listed once.
        if (std::find(g_motor_mods.begin(), g_motor_mods.end(), mod) == g_motor_mods.end()) {
            g_motor_mods.push_back(mod);
        }
    }
    g_host->motors(mod, port, small_motor != 0, static_cast<std::uint8_t>(large_motor));

    return OPENRAC_HOOK_OK;
}

}  // namespace openrac::mods::detail
