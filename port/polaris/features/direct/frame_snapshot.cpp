// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Where a pixel of the game's draw buffer is (frame_snapshot.h).

#include "polaris/features/direct/frame_snapshot.h"

namespace openrac::renderer {

// NOLINTNEXTLINE(readability-function-size): public API with two outputs, kept for its callers
bool frame_pixel(
    std::uint32_t base, std::uint32_t width, int x, int y, int& frame_x, int& frame_y
) {
    // Only a block inside the draw buffer, on a page start, with a width, is in the frame.
    if (base < g_draw_buffer_block || (base - g_draw_buffer_block) % 32 != 0 || width == 0) {
        return false;
    }

    const int page = static_cast<int>((base - g_draw_buffer_block) / 32)
                     + (y / 32) * static_cast<int>(width) + x / 64;
    frame_x = (page % static_cast<int>(kDrawBufferWidth)) * 64 + x % 64;
    frame_y = (page / static_cast<int>(kDrawBufferWidth)) * 32 + y % 32;

    return frame_y < g_draw_buffer_lines;
}

}  // namespace openrac::renderer
