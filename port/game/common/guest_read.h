// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads values from a copy of the game's memory, by their address in the game.

#pragma once

#include <cstdint>
#include <cstring>
#include <span>

#include "openrac/guest.h"

namespace openrac::host {

// Returns the `T` at guest `address`, mapped into `ram`'s size; zero when it runs past the end.
template <typename T>
T read_guest(std::span<const std::uint8_t> ram, std::uint32_t address) {
    T value{};

    address = openrac_guest_ram_address_for_size(address, static_cast<std::uint32_t>(ram.size()));

    // An address past the end of memory reads as zero, never out of bounds.
    if (address + sizeof(T) <= ram.size()) {
        std::memcpy(&value, ram.data() + address, sizeof(T));
    }

    return value;
}

}  // namespace openrac::host
