// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Modifier keys SDL still holds that the system has let go.
#pragma once

#include <cstddef>

namespace openrac::platform {

// Clears from `keys` (SDL scancodes, `count` of them) each modifier (Shift, Ctrl, Alt, Win/Cmd)
// that SDL holds but the system says is up. An Alt+Tab can swallow Alt's key-up, so SDL keeps Alt
// down until it is pressed again: a key bound to Alt (Deadlocked's Walk) stays held all session.
// Windows only; elsewhere it leaves `keys` as they are.
void let_go_stuck_modifiers(bool* keys, std::size_t count);

}  // namespace openrac::platform
