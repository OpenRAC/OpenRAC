// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods built into Up Your Arsenal's program (built_in_mods.h): the keyboard and mouse
// (keyboard_mouse/keyboard_mouse.h), with the manifest it shares with the other games.

#include "game/common/built_in_mods.h"

#include "game/rac3/keyboard_mouse/keyboard_mouse.h"

// The shared manifest's text (generated: openrac_rac3_built_in_manifests.cpp).
// NOLINTNEXTLINE(readability-identifier-naming): cmake/Games.cmake generates this symbol by name
extern const unsigned char openrac_keyboard_mouse_manifest[];

namespace openrac::mods {

std::vector<BuiltIn> built_in_mods() {
    return {
        {reinterpret_cast<const char*>(openrac_keyboard_mouse_manifest),
         keyboard_mouse::query,
         keyboard_mouse::load}
    };
}

}  // namespace openrac::mods
