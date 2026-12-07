// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The iOS app's start (ios/bootstrap.mm): there is no command line, so this makes one.
#pragma once
#include <string>
#include <vector>

namespace openrac::platform {
// Returns the command line the game runs with on iOS, in place of main's: `--data` and `--levels`
// at the game's folder in the app's Documents, a window, no mods. Shows the import screen first and
// waits until the game's files are there. Aborts when the app was built for another game.
std::vector<std::string> ios_arguments();
}  // namespace openrac::platform
