// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Developer tools: every tick's display list, as the port walked it, appended to one file
// (OPENRAC_LIST_STREAM). The test-only PS2 model (tools/interpreter, openrac-gsref) draws the
// same lists, so its picture of a tick can be compared with the port's (docs/port/RENDER_ORACLE.md).
//
// File: the 8 bytes "ORLSTRM1", then one record a tick: the 4 bytes "ORLT", the tick (u32), the
// level (s32), the size (u32) and that many bytes of VIF data. Little endian. An image the game
// uploads outside its lists (sceGsExecLoadImage) is a record "ORLI" of the same layout, between
// the ticks, its VIF data a DIRECT transfer of the image. A routine the port draws natively is a
// record "ORLQ": entry, a0, a1, a2, gp, the list pointer's address, a count of memory ranges
// (u32 each), then each range: address, size, bytes (padded to 4). The model runs the retail
// routine with that memory and draws what it writes to the list. Reading the game memory only, it cannot
// change the game.
#pragma once

#include <cstdint>
#include <span>

namespace openrac::frontend::list_stream {

// Whether OPENRAC_LIST_STREAM names a file: write() does nothing otherwise.
bool armed();

// Appends one tick's list.
void write(std::uint64_t tick, int level, std::span<const std::uint8_t> vif);

// Appends an image upload: its destination (base in 64-word blocks, width in 64-pixel units,
// format, rectangle) and its pixels, packed as the GS takes them.
void write_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
);

// Appends a call of a game routine the port draws natively. memory: the ranges' bytes, in order.
void write_call(
    std::span<const std::uint32_t> head,
    std::span<const std::uint32_t> ranges,
    std::span<const std::uint8_t> memory
);

}  // namespace openrac::frontend::list_stream
