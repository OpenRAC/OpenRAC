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

// Copies the list at `chain` out of `ram` onto the end of `earlier` (the picture's lists sent before
// it, State::sent_lists), as one VIF stream with each DMA tag's address and offset. The chain is
// followed as the DMA controller follows a source chain (the tag's upper half goes to VIF, as the
// game's lists are sent with TTE).
TickDisplayList capture_display_list(
    std::span<const std::uint8_t> ram, std::uint32_t chain, TickDisplayList earlier
);

// Walks the captured `list` into `decoded`: the 2D path's length, the effect strips, their images and
// uploads. `recording`: the frame recorder's commands to place in it, or null when none matched.
void walk_display_list(
    const TickDisplayList& list,
    const renderer::FrameRecording* recording,
    DecodedDisplayList& decoded
);

// Adds the strips of `recording`, a frame handed over in commands alone, and their images to
// `decoded`, in the order of their calls.
void take_recorded_strips(const renderer::FrameRecording& recording, DecodedDisplayList& decoded);

}  // namespace openrac::frontend
