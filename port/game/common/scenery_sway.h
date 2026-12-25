// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The wind that sways trees and bushes, replayed from the game's memory. All three PS2 games share
// the code: TieProc (rac1 0x236694, rac2 0x2F16C8, rac3 Veldin 0x4B3D44) and ShrubProc (rac1
// 0x2292F0, rac2 0x2E1938, rac3 Veldin 0x4A6188) lean each instance of a class whose mode asks for
// it. Only the places of the tables and a tie's records differ. Nothing here draws.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace openrac::host {

// How a game keeps a tie class and its instances. A shrub's are the same in every game.
struct TieSwayLayout {
    std::uint32_t mode = 0;     // u16 in the class: bits 0 and 3 leave it out, bits 1 and 2 sway it
    std::uint32_t count = 0;    // u16 in the class: its instances
    std::uint32_t records = 0;  // u32 in the class: its first 0x20-byte instance record
    // Whether `records` is the number of the first record in the level's array, not its address.
    bool records_by_number = false;
    // Whether a record points at its matrix block (+0x10); else it has the block's number (u16
    // at +0x12).
    bool block_pointers = false;
    std::uint32_t block_size = 0x40;  // The bytes from one matrix block to the next.
};

// Going Commando's and Up Your Arsenal's tie classes; Ratchet & Clank's are in its shrub_proc.h.
inline constexpr TieSwayLayout kRac2TieSway{.mode = 0x3C, .count = 0x3E, .records = 0x20};
inline constexpr TieSwayLayout kRac3TieSway{
    .mode = 0x3C, .count = 0x3E, .records = 0x20, .records_by_number = true
};

// Where the loaded program keeps what the wind reads. 0 is a word the program does not have.
//
// Each layer's globals are a run of words: the number of classes, then (shrubs) the number of
// instances at +4, (ties) the records at +4 and the number of instances at +0x10, and for both the
// matrix blocks past them.
struct SwayAddresses {
    std::uint32_t tie_classes = 0;    // TieProc's table of class pointers
    std::uint32_t tie_globals = 0;    // the tie globals
    std::uint32_t shrub_classes = 0;  // ShrubProc's table of class pointers
    std::uint32_t shrub_globals = 0;  // the shrub globals
    std::uint32_t frames = 0;         // the counter the frame loop raises each frame
    std::uint32_t eye = 0;            // the camera's position, three floats
};

// The lean of each tie (0) and shrub (1) this frame (assets/geometry/shrub.h wind_sway), in the
// game's instance order; (0, 0) for one that stands still. A layer is empty when no class of it
// sways or its globals are not set up.
std::array<std::vector<std::array<float, 2>>, 2> scenery_sway(
    std::span<const std::uint8_t> ram, const SwayAddresses& a, const TieSwayLayout& ties
);

}  // namespace openrac::host
