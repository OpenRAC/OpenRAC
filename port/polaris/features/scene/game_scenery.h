// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the game says of a level's scenery and sky each tick, for LevelScene (level_renderer.h).

#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace openrac::scene {

// The ties and shrubs as the game holds them this tick (GameProfile::scenery_matrices), one per
// instance as loaded in each layer's order: the matrices' first three columns and translation; and
// per tie its bounding sphere and the point lights its record lists (+0x1A, four nibbles, 0xF
// ends). Empty: drawn as loaded.
struct GameScenery {
    // The ties' (0) and the shrubs' (1) matrices, each tie's bounding sphere and light list.
    std::array<std::vector<std::array<float, 12>>, 2> matrices;
    std::vector<std::array<float, 4>> tie_spheres;
    std::vector<std::uint16_t> tie_lights;
    // The same of the shrubs (their records' +0 and +0x1E).
    std::vector<std::array<float, 4>> shrub_spheres;
    std::vector<std::uint16_t> shrub_lights;
    // Per tie and per shrub, nonzero where the game has hidden it in its record: a tie's +0x1E bit
    // 2, a shrub's +0x16 bit 0, which Going Commando's TieProc (0x2F133C) and ShrubProc
    // (0x2E15B0) test to leave it undrawn. Empty: none hidden.
    // The frontend also applies the scaled draw-distance limits.
    // Camera PVS and near-plane culls leave shadow casters resident; the visible pass applies them.
    std::vector<std::uint8_t> tie_hidden;
    std::vector<std::uint8_t> shrub_hidden;
    // Each terrain fragment's occlusion word, in the game's fragment order (its tfrag records'
    // +0x3B byte and +0x3A bit), for a game whose frame mask stands in for a baked grid
    // (LevelScene::set_game_pvs). Empty: the words as loaded.
    std::vector<std::uint16_t> terrain_occlusion;
    // Each terrain fragment's bounding sphere, in the same order, in world units.
    std::vector<std::array<float, 4>> terrain_spheres;
    // Per terrain fragment, nonzero where it is past the terrain's far cull this tick (the
    // level's, 960 units, times Draw distance). Empty: none.
    std::vector<std::uint8_t> terrain_far;
    // The ties a mod hides (openrac_api.tie_hide), sorted: for every game, with or without the
    // records above.
    std::vector<int> mod_hidden_ties;
    // Per tie (0) and per shrub (1), TieProc's and ShrubProc's wind lean this tick
    // (GameProfile::scenery_sway): x and y move by these times the height above the instance's
    // origin. Empty: none of the layer sways.
    std::array<std::vector<std::array<float, 2>>, 2> sway;
};

// Which of the sky's shells a sky pass draws. The game draws its sky's sprites (stars, glows)
// between two of the shells: the shells drawn before them lie under the sprites, the others over
// them (FrameInput::sky_shells_under_sprites).
enum class SkyShells : std::uint8_t {
    All,           // every shell, then the fog overlay
    UnderSprites,  // the shells the game drew before the sprites
    OverSprites,   // the other shells, then the fog overlay
};

}  // namespace openrac::scene
