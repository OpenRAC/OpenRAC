// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame kept for the game's read-back, and where the game's draw buffer is.

#pragma once

#include <cstdint>

#include "polaris/gpu/texture.h"

namespace openrac::renderer {

// The game reading its frame buffer back (the pause and vendor menus keep the frame they open over,
// and draw it under themselves). The port answers the read with the frame it drew, scaled to the
// game's pixels (frame_pixel says where each one is), and keeps that frame at full resolution here:
// the menus are drawn over this texture (FrameOp::LastFrame, or the picture it is recorded as).
struct FrameSnapshot {
    gpu::Texture frame;    // the frame as drawn (first row at the bottom)
    unsigned texture = 0;  // its name, 0 before a frame is kept
    // The port picture id it is drawn as (openrac_frame_snapshot_world), 0 for none.
    std::uint32_t picture = 0;
};

// The frame kept for the game's read-back.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline FrameSnapshot g_frame_snapshot;

// The draw buffer the games draw the frame in, read back and write into: 8 x 64 pixels wide, right
// after the display buffer. Where it is and how tall follow the display the game sets
// (set_draw_buffer_block): PAL Ratchet & Clank's 512-line display puts it at block 0x1000, 448
// lines tall; the 448-line display of its 60 Hz mode (and of the NTSC games) at 0xE00, 416 lines.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline std::uint32_t g_draw_buffer_block = 0x1000;
// The draw buffer's height in lines.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline int g_draw_buffer_lines = 448;
// The draw buffer's width, in 64-pixel units.
inline constexpr std::uint32_t kDrawBufferWidth = 8;

// Sets where the draw buffer starts and how many lines it has.
inline void set_draw_buffer_block(std::uint32_t block, int lines) {
    g_draw_buffer_block = block;
    g_draw_buffer_lines = lines;
}

// Where pixel (x, y) of a PSMCT32 rectangle at block `base`, `width` 64-pixel units wide, is in the
// draw buffer: through the chip's 64 x 32 pixel pages (the same pages whichever buffer width the
// transfer gives). False if the base is not on a page of the draw buffer.
bool frame_pixel(std::uint32_t base, std::uint32_t width, int x, int y, int& frame_x, int& frame_y);

}  // namespace openrac::renderer
