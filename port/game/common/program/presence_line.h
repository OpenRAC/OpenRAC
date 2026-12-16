// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which of the lines a game gives for the launcher's Discord presence (openrac_game_presence, asked
// each frame) is worth saying: one that changed and then stayed for a while. A screen passed
// through, or a player count that steps as a room fills, is not said, for Discord takes few
// updates.

#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace openrac::program {

// The line last said and the one that waits to be. A value type; the game's thread alone uses one.
class PresenceLine {
public:
    // The frames a new line stays the same before it is said: one to two seconds at the games' 50
    // or 60 frames a second.
    static constexpr int kSettleFrames = 60;

    // Takes this frame's line. Returns it on the frame it has lasted kSettleFrames and differs from
    // the last one returned, nothing on every other. Before the first, the last one is empty.
    std::optional<std::string> next(std::string_view line);

private:
    std::string m_said;     // The line last returned.
    std::string m_waiting;  // The line seen last frame.
    int m_frames = 0;       // How many frames in a row m_waiting was seen.
};

}  // namespace openrac::program
