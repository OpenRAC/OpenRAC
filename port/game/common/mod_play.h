// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' play calls (openrac_mod.h, interface 1.8: multiplayer), on the game's play
// (game_host.h, openrac_game_play): its phase and level, the hero's pose, the figures the mods made
// (whose they are, in which level load), the start or travel a mod asked for, kept until the frame
// is over (play_update), and the memory card's saves. mods.cpp puts them in the table.

#pragma once

#include <filesystem>

#include "openrac/game_host.h"
#include "openrac/openrac_mod.h"

namespace openrac::mods {

// Fills the play members of `api`, on `play` (null: the game has none) with the saves in `cards`
// (the memory card's folder, openrac_game_card_dir).
void fill_play_api(
    openrac_api& api, const openrac_game_play* play, const std::filesystem::path& cards
);

// Fills the members of interface 1.12 (the hero moved by a mod, the collision triangles, props and
// sounds), on `play` and the host's sound calls (mods.h, Host).
struct Host;
void fill_motion_api(openrac_api& api, const Host& host);

// The mod whose openrac_mod_load runs now (null: none): the gate and the hit watcher are taken
// only then; and the game's calls into the world set (game_host.h).
void play_loading(const openrac_mod* mod);

// Each frame: whether the level now is one a built-in mod's world calls run on (a level its pack
// holds files for); the game's own levels never call them.
void follow_built_in_level();

// What the game shows now, as an overlay's phase (openrac_overlay.phase): OPENRAC_OVERLAY_PLAYING,
// _MENU or _SCENE in a level, 0 elsewhere (the title, a load).
std::uint32_t overlay_phase_now();
// Whether a mod asked, in this level load, for the camera's visibility checks to be skipped.
bool camera_visibility_bypassed();
// Whether the game reports the view built from a camera it did not make (openrac_game_play).
bool host_camera_overridden();
// Gives in `x` and `y` the offset a mod set in this level load for the ammo panel `handle`; false
// when no mod set one, and then `x` and `y` are left as they were.
bool ammo_panel_offset(int handle, int& x, int& y);

// Forgets the figures and a pending start or travel (mods::reset, the tests).
void reset_play();

// Takes figures of `mod` back: they go with the mod that made them (a mod that failed to load).
void drop_figures(const openrac_mod* mod);

}  // namespace openrac::mods
