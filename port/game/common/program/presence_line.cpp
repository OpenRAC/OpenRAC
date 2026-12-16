// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The presence line's wait (presence_line.h).

#include "program/presence_line.h"

namespace openrac::program {

std::optional<std::string> PresenceLine::next(std::string_view line) {
    // Another line than last frame's starts its wait again.
    if (line != m_waiting) {
        m_waiting = line;
        m_frames = 0;
    }

    // What was said already stands, however long it lasts.
    if (m_waiting == m_said) {
        return std::nullopt;
    }

    // Not settled yet.
    if (++m_frames < kSettleFrames) {
        return std::nullopt;
    }

    m_said = m_waiting;

    return m_said;
}

}  // namespace openrac::program
