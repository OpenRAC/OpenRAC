// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// ShrubProc's choice of what to draw of each shrub (NTSC-U boot 0x228BE8; each level program has
// the same code at other addresses), replayed from the game's memory: which instances it culls,
// the alpha it draws each mesh at, and the billboards it draws in place of the far ones, with the
// sprites' corners. Nothing here draws.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "game/common/profile.h"
#include "game/rac1/game_state.h"

namespace openrac::game::rac1 {

// The class pointer table ShrubProc walks (the decomp's shrub_class_table) in the program
// loaded: `level` 0..18, or the boot program's for any other.
std::uint32_t shrub_class_table(bool ntsc, int level);

// ShrubProc for the frame: one entry per shrub instance, in the game's instance order (the
// loader's, the export's), seen from the camera in `a`'s blocks. Empty when the shrub globals or
// `class_table` are not usable.
std::vector<host::ShrubDraw> shrub_proc(
    std::span<const std::uint8_t> ram, const GameAddresses& a, std::uint32_t class_table
);

// The class pointer table TieProc walks in the program loaded: `level` 0..18, or the boot
// program's for any other.
std::uint32_t tie_class_table(bool ntsc, int level);

// The frame counter TieProc's and ShrubProc's wind reads in the program loaded: `level` 0..18, or the boot
// program's for any other.
std::uint32_t sway_frame_counter(bool ntsc, int level);

// ShrubProc's wind lean for the frame (assets/geometry/shrub.h wind_sway), one per shrub instance
// in the game's order, (0, 0) for one that stands still now; empty when no class of the level
// sways or the shrub globals or `class_table` are not usable. `frame_counter` as
// sway_frame_counter() gives it.
std::vector<std::array<float, 2>> shrub_sway(
    std::span<const std::uint8_t> ram,
    const GameAddresses& a,
    std::uint32_t class_table,
    std::uint32_t frame_counter
);

// TieProc's wind lean for the frame (the same shear as the shrubs', its phase from the tie's block
// address), one per tie in the game's order, (0, 0) for one that stands still now; empty when no
// class of the level sways or the tie globals or `class_table` are not usable. `frame_counter` as
// sway_frame_counter() gives it; `level` as for tie_class_table().
std::vector<std::array<float, 2>> tie_sway(
    std::span<const std::uint8_t> ram,
    const GameAddresses& a,
    std::uint32_t class_table,
    std::uint32_t frame_counter,
    int level
);

}  // namespace openrac::game::rac1
