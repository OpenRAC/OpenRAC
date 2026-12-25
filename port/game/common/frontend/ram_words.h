// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads words of the game's memory as the frontend holds it: a span of bytes, read only.
#pragma once

#include <cstdint>
#include <cstring>
#include <span>

#include "openrac/guest.h"

namespace openrac::frontend {

// Returns the 32-bit word at game address `at`, mirrors folded; 0 when it is past `ram`'s end.
inline std::uint32_t word_at(std::span<const std::uint8_t> ram, std::uint32_t at) {
    std::uint32_t w = 0;

    at = openrac_guest_ram_address_for_size(at, static_cast<std::uint32_t>(ram.size()));

    // A word past the end of the game's memory reads 0.
    if (at + 4 <= ram.size()) {
        std::memcpy(&w, ram.data() + at, 4);
    }

    return w;
}

}  // namespace openrac::frontend
