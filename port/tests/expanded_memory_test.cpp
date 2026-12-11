// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The larger guest arena used only by mounts with expanded level streams. The expected values come
// from the guest memory map's constants (openrac/guest.h) and arithmetic on them.

#include "check.h"
#include "openrac/guest.h"
#include "openrac/memory.h"

namespace {

// Returns the guest word at `address`, as GREF reads and writes it.
std::uint32_t& guest_word(gaddr address) {
    return *reinterpret_cast<std::uint32_t*>(openrac_guest_base + address);
}

}  // namespace

int main() {
    using openrac::runtime::Memory;
    const Memory& memory = Memory::create(GUEST_RAM_EXPANDED_SIZE);

    CHECK(memory.ram_size() == GUEST_RAM_EXPANDED_SIZE);
    CHECK(openrac_guest_ram_size == GUEST_RAM_EXPANDED_SIZE);
    CHECK(memory.mapped(GUEST_RAM_EXPANDED_SIZE - 4, 4));
    // The arena ends where the EE's registers begin (0x10000000): it never runs into them, and an
    // access across its end is no mapped memory.
    CHECK(GUEST_RAM_EXPANDED_SIZE <= GUEST_EE_REGS);
    CHECK(!memory.mapped(GUEST_RAM_EXPANDED_SIZE - 2, 4));
    CHECK(Memory::snapshot_size() > GUEST_RAM_SIZE);
    CHECK(openrac_guest_ram_address_for_size(0x03FFFFFFu, GUEST_RAM_EXPANDED_SIZE) == 0x03FFFFFFu);
    CHECK(
        openrac_guest_ram_address_for_size(
            GUEST_RAM_UNCACHED + 0x03FFFFFFu, GUEST_RAM_EXPANDED_SIZE
        )
        == 0x03FFFFFFu
    );
    CHECK(
        openrac_guest_ram_address_for_size(
            GUEST_RAM_UNCACHED_ACCEL + 0x03FFFFFFu, GUEST_RAM_EXPANDED_SIZE
        )
        == 0x03FFFFFFu
    );
    // RAC1's level archives load below 0x01FF8000: in expanded RAM that mark keeps its distance
    // from the top, under the RAC1 reservations.
    CHECK(
        OPENRAC_RAM_TOP(0x01FF8000u)
        == GUEST_RAM_EXPANDED_SIZE - OPENRAC_EXPANDED_RAC1_RESERVE - (GUEST_RAM_SIZE - 0x01FF8000u)
    );
    guest_word(0x03FFFFFCu) = 0xC0DEC0DEu;
    CHECK(guest_word(0x03FFFFFCu) == 0xC0DEC0DEu);

    // The uncached views of RAM exist only where the platform maps aliases of the arena.
    if (memory.has_aliases()) {
        CHECK(guest_word(GUEST_RAM_UNCACHED + 0x03FFFFFCu) == 0xC0DEC0DEu);
        CHECK(guest_word(GUEST_RAM_UNCACHED_ACCEL + 0x03FFFFFCu) == 0xC0DEC0DEu);
    }

    return openrac::test::result();
}
