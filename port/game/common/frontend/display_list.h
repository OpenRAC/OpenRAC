// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The display list the game sent for a tick, read from its memory and walked once: where the frame
// recorder's commands go in it, and the effect strips it draws with a VU1 program. The 2D layer and
// the world are not drawn from it (docs/port/FRAME_RECORDER.md).
//
// Game thread only.
#pragma once

#include <cstdint>
#include <span>

#include "game/common/frontend/state.h"

namespace openrac::frontend {

// Copies the lists at `earlier` (sent before this tick's, program/picture_lists.h) and then the one
// at `chain` out of `ram` into one VIF stream, with each DMA tag's address and offset. The chain is
// followed as the DMA controller follows a source chain (the tag's upper half goes to VIF, as the
// game's lists are sent with TTE).
TickDisplayList capture_display_list(
    std::span<const std::uint8_t> ram, std::uint32_t chain, std::span<const std::uint32_t> earlier
);

// Walks the captured `list` into `decoded`: the 2D path's length, the effect strips, their images and
// uploads. `recording`: the frame recorder's commands to place in it, or null when none matched.
void walk_display_list(
    const TickDisplayList& list,
    const renderer::FrameRecording* recording,
    DecodedDisplayList& decoded
);

}  // namespace openrac::frontend
