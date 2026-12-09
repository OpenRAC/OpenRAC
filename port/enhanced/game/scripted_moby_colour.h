// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The colours the game's scripts write to mobys (a flash, a lit target), so the enhanced lighting
// keeps them instead of replacing them with baked light.

#pragma once
#include <cstdint>
#include <unordered_map>

namespace openrac {
// Explicit gameplay RGB writes, independent of environmental/point-light changes.
class ScriptedMobyColours {
public:
    // Records that the game wrote `colour` to the moby at `address` in `level`.
    void set(int level, std::uint32_t address, unsigned colour) {
        // Addresses belong to one level, so a new level clears them.
        if (level != m_level) {
            m_colours.clear();
            m_level = level;
        }

        m_colours[address] = colour & 0xffffffu;
    }

    // Returns true when `current` is still the colour the game wrote there.
    bool matches(int level, std::uint32_t address, unsigned current) const {
        const auto found = m_colours.find(address);

        return level == m_level && found != m_colours.end()
               && found->second == (current & 0xffffffu);
    }

private:
    int m_level = -999;  // Level of the recorded writes.
    // RGB written per moby address.
    std::unordered_map<std::uint32_t, unsigned> m_colours;
};
}  // namespace openrac
