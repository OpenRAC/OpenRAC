// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The motion log: what moved between two shown frames, for finding a stutter.

#pragma once

#include "game/common/frontend/state.h"

namespace openrac::frontend {

// OPENRAC_MOTION_LOG (log_motion, note_between).
bool motion_log_on();

// OPENRAC_MOTION_LOG: each frame drawn, the tick it is drawn from, how far between ticks, the time
// since the frame before and what it cost, then the eye and the fastest moby of the tick (the ship
// in a flight): each drawn part way ("blend") or where the tick left it ("snap") and why
// (motion_reason; "cut" a turn too far, "new" no last place), its move in the tick and where it is
// drawn. Frames whose drawn places repeat or jump show stepping; long frame times, real drops.
void log_motion(const FramePresentation& output);

// Logs the submitted interpolation fraction using window-thread pacing state.
void log_pacing(const FramePresentation& output);

}  // namespace openrac::frontend
