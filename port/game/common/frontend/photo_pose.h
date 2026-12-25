// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's poses: Ratchet drawn in a frame of one of his own animations from the disc (his
// class's sequences), in place of the pose the game left him in. Only the picture changes: the
// kept scene's joint matrices for him, and for the mobys he wears and holds, are written over, read from the game's memory, which is
// never written. A change of pose blends over a moment; "Game" gives his own pose back.

#pragma once

#include <optional>

#include "game/common/frontend/state.h"

namespace openrac::frontend {

// Writes the hero's pose in `kept` (the scene the next frames are drawn from): `choice`'s, or the
// game's own with none, blending from the pose drawn last over `seconds` of the frame's time.
void pose_hero(Kept& kept, std::optional<PoseChoice> choice, float seconds);

// How many sequences the hero's class had when pose_hero last looked (0 with no hero): the poses
// to pick from. Any thread.
int hero_pose_count();

}  // namespace openrac::frontend
