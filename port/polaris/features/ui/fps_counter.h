// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame-rate counter (the player's `show_fps` setting): how many frames a second the window
// shows and the whole time between presentations, in a corner of the picture (`Corner`). Counted over the frames
// actually shown, so it tells a frame cap, a display's refresh and a slow frame apart from the
// game's own tick rate, which never changes.
// F2 also offers separate CPU work and measured GPU-pass times; see docs/port/SETTINGS.md.
#pragma once

#include <chrono>
#include <cstdint>

namespace openrac::renderer::ui::fps_counter {

// Player-facing display modes, passed by the host without depending on its settings module.
enum class Mode {
    Off,
    Basic,
    Timings,
    Count
};

// The picture's corner the counter sits in (the player's `fps_place` setting).
enum class Corner {
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
    Count
};

// Records a completed presentation; `swap_seconds` is the duration of its swap call.
// Called even when hidden; CPU time includes all intervening work and waits except swap.
// Detailed mode consumes completed profiler frames without waiting for GPU results.
void frame_drawn(std::chrono::steady_clock::time_point now, double swap_seconds, Mode mode);

// Draws the counter in `corner` of a framebuffer of one sample a pixel, width x height, its glyphs
// in `ink` over a box of `paper` (RGBA, red in the low byte: the host's game accent and theme).
// The graphics device is open.
void draw(
    unsigned framebuffer,
    int width,
    int height,
    std::uint32_t ink,
    std::uint32_t paper,
    Corner corner = Corner::TopLeft
);

// Frees what it made on the GPU (the graphics device is still open).
void release();

}  // namespace openrac::renderer::ui::fps_counter
