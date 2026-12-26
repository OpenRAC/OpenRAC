// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The rows OpenRAC draws in the game's own menus, as the mods read them and draw them in its place
// (openrac_mod.h, interface 1.43: menu_view, menu_row, menu_rows_take). The game's side publishes
// what a menu shows each time it draws it; a menu no longer drawn is gone two ticks later. Only the
// game's thread uses it.

#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "openrac/openrac_mod.h"

namespace openrac::mods::menu_rows {

// One row on the screen: openrac_menu_row's fields.
struct Row {
    std::string label;                           // UTF-8
    std::string value;                           // UTF-8, "" for none
    std::uint32_t kind = OPENRAC_MENU_ROW_TEXT;  // an OPENRAC_MENU_ROW_* kind
    std::uint32_t flags = 0;  // OPENRAC_MENU_ROW_* flags, _PLACED when `x` to `height` count
    int item = 0;             // its place among all the rows, or a save's slot
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;  // in the game's 512 x 448 units
};

// What a menu shows: openrac_menu_view's fields and its rows.
struct Shown {
    std::string title;      // UTF-8
    std::string question;   // UTF-8, "" for none
    int first = 0;          // the page's row that is the first on the screen
    int total = 0;          // how many rows the page has
    std::vector<Row> rows;  // the ones on the screen, top first
};

// Menu `menu` (one OPENRAC_MENU_* bit) shows `shown` now. Returns whether a mod draws its rows, so
// that the caller leaves their texts out: one took them, and its overlay draws in this phase.
bool publish(std::uint32_t menu, Shown shown);
// Whether a mod draws the rows of `menu` in this phase.
bool taken(std::uint32_t menu);
// What `menu` shows now, or null while it is not on the screen.
const Shown* shown(std::uint32_t menu);

// Mod `mod` draws the rows of `menus` from now on, in place of those it had. Returns OPENRAC_OK,
// OPENRAC_E_TAKEN when another mod has one of them, or OPENRAC_E_UNKNOWN for another bit.
int take(const openrac_mod* mod, std::uint32_t menus);
// `mod` unloads: OpenRAC draws its rows again.
void drop(const openrac_mod* mod);
// The mods' overlays draw now on a picture `aspect` times as wide as it is tall. The game's menus
// keep the 4:3 middle of a wider one, so the rows' boxes do too (fit_x, fit_width).
void set_aspect(float aspect);
// Returns where `x`, a place across the game's own 512 units, is across the whole picture's.
float fit_x(float x);
// Returns how wide `width` of the game's own 512 units is in the whole picture's.
float fit_width(float width);

// A tick ended: a menu not published since the one before last is no longer on the screen.
void tick();
// Every mod unloaded.
void reset();

}  // namespace openrac::mods::menu_rows
