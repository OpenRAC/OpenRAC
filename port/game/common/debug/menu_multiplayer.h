// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One body per group on the Multiplayer page shared by desktop and touch.
#pragma once

namespace openrac::frontend::debug_overlay::multiplayer {

void players();
void friends();
void invites();
void blocked();
void account();
void connection();
void filters();
void hosting();
bool can_admin();
void admin();

// Drop private edits and roster selections when a session ends.
void clear();

}  // namespace openrac::frontend::debug_overlay::multiplayer
