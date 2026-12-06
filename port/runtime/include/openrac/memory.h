// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Game memory: the 4 GB reservation whose offsets are the console's
// addresses (guest.h has the map). One per process.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "openrac/guest.h"

namespace openrac::runtime {

// Game memory: the reservation, its base and the size of main RAM in use. One per process, made by
// create and never destroyed; not copied.
class Memory {
public:
    // Reserves the 4 GB, maps main RAM (with its uncached aliases where the
    // platform can alias pages), the scratchpad and its guard, the register
    // pages and the port's region, and sets openrac_guest_base. Ends the program if the
    // reservation fails.
    static Memory& create(std::uint32_t ram_size = GUEST_RAM_SIZE);
    // Returns the one Memory. Ends the program if create has not run.
    static Memory& get();

    // The one Memory is never copied or moved: openrac_guest_base points into it. It is never
    // destroyed either, so its destructor does nothing.
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
    Memory(Memory&&) = delete;
    Memory& operator=(Memory&&) = delete;
    ~Memory() = default;

    // Returns where game memory starts in the host's address space.
    [[nodiscard]] std::uint8_t* base() const { return m_base; }

    // Returns the size of main RAM in use.
    [[nodiscard]] std::uint32_t ram_size() const { return m_ram_size; }

    // True when main RAM is visible at its uncached addresses as well
    // (Linux and macOS; Windows 10 1803 and later).
    [[nodiscard]] bool has_aliases() const { return m_aliases; }

    // The host bytes at [address, address + size). Ends the program if the
    // range is not mapped.
    std::span<std::uint8_t> bytes(gaddr address, std::size_t size);

    // True if the whole range is mapped.
    [[nodiscard]] bool mapped(gaddr address, std::size_t size) const;

    // Zeroes main RAM and every region a snapshot keeps (the scratchpad, the register pages, the
    // port's region) and puts the game stack pointer back at its top. The port's worlds region
    // keeps its contents; the string and static allocations are not reset.
    void clear();

    // Snapshots copy the backed guest regions in a stable order (RAM, then the plain regions in
    // guest.h). Allocation metadata and game-specific host runtime state are saved by the caller.
    //
    // Returns the bytes a snapshot takes.
    static std::size_t snapshot_size();
    // Copies the regions into `out`, which must be snapshot_size() bytes. False when it is not.
    [[nodiscard]] bool save_snapshot(std::span<std::uint8_t> out) const;
    // Copies the regions back from `in`, saved with the allocation state `allocations`, keeping
    // what this process allocated since at its addresses. False when `in` is not snapshot_size()
    // bytes or the states do not fit.
    bool restore_snapshot(
        std::span<const std::uint8_t> in, const openrac_guest_allocation_state& allocations
    );

    // The game address that a host address inside the reservation stands
    // for, or false. Used by the crash handler.
    bool contains(const void* host, gaddr* address) const;

private:
    Memory() = default;
    // Maps the regions into the reservation.
    void map_all();

    // The reservation's start, or null before create.
    std::uint8_t* m_base = nullptr;
    // True when main RAM is visible at its uncached addresses as well.
    bool m_aliases = false;
    // The size of main RAM in use.
    std::uint32_t m_ram_size = GUEST_RAM_SIZE;
};

// Installs a handler that reports an access to an unmapped game address
// (with the address and the function being run, when known) before the
// program ends.
void install_crash_handler();

// Windows: a library the program loads itself (the disc part, a native mod). A fault in its code
// is reported at once, like one in the program. A fault in any other library (an overlay, a
// driver) may be one that library catches itself, so it is reported only if nothing catches it.
// No-ops elsewhere.
void add_own_library(const void* module);
// Forgets a library add_own_library was given.
void remove_own_library(const void* module);

// A debugging aid (OPENRAC_GUARD): the write after the first `skip` into [address, address + bytes)
// of game memory is reported with the host's stack and ends the program. Other writes to the same
// pages pass; on x86-64 Linux the guard is armed again after that one instruction (a single step),
// elsewhere the pages stay open until it is called again (once a frame). POSIX only.
void guard_writes(gaddr address, std::uint32_t bytes, std::uint32_t skip = 0);

// OPENRAC_SOFT_FAULTS: an access to a game address that is not mapped does not end the program. The
// page is mapped, zero at first, for the rest of the tick, and the access counted against it and
// the game function that made it. POSIX only.
struct SoftFault {
    // The page's game address.
    gaddr page = 0;
    // True for a write, false for a read.
    bool write = false;
    const char* function =
        nullptr;             // the innermost translated function, or null when none is named
    unsigned long hits = 0;  // ticks in which that function touched that page
};

// Closes the pages opened since the last call, so the next tick's accesses count too: once a tick.
void rearm_soft_faults();

// The pair at `index` (a pair is a page and the function), or null past the last.
const SoftFault* soft_fault_at(unsigned index);

}  // namespace openrac::runtime
