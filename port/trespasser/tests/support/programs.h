// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * The disc's programs, as proof/programs.py writes them for the test programs that link the port's
 * runtime: the relocation's setup, then each program's parts. All numbers are 32-bit words.
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "common/crash.h"
#include "openrac/guest.h"
#include "openrac/memory.h"

namespace openrac::crash {
// The runtime reports a fatal error through it: here it only stops.
[[gnu::used]] inline const char* report(const char*, Kind) {
    std::abort();
}
}  // namespace openrac::crash

namespace openrac::runtime {
// Memory asks for the page faults it let pass: none here.
[[gnu::used]] inline const SoftFault* soft_fault_at(unsigned) {
    return nullptr;
}
}  // namespace openrac::runtime

namespace proof {

// A run of a program's bytes.
struct Part {
    std::uint32_t base;
    std::vector<std::uint8_t> bytes;
};

// A program of the disc; level -1 is the executable.
struct Program {
    int level;
    std::vector<Part> parts;
};

// The file that the tool wrote for the test program.
inline std::FILE* g_in;

// Reads `size` bytes, or stops the program.
inline void read_bytes(void* to, std::size_t size) {
    if (size != 0 && std::fread(to, 1, size, g_in) != size) {
        std::fprintf(stderr, "the input file ends too early\n");
        std::exit(2);
    }
}

// Reads one number.
inline std::uint32_t word() {
    std::uint32_t value = 0;
    read_bytes(&value, sizeof value);
    return value;
}

// Sets the relocation as the game's start does; returns what $gp holds.
inline std::uint32_t read_setup() {
    const std::uint32_t low = word(), high = word(), gp = word();
    const std::uint32_t range_low = word(), range_high = word();
    const std::uint32_t base = word(), size = word();
    std::vector<std::uint8_t> exe(size);
    read_bytes(exe.data(), size);
    openrac_guest_set_relocation(low, high, gp, exe.data(), base, size);

    if (range_high != 0) {
        openrac_guest_set_level_range(range_low, range_high);
    }

    return gp;
}

// Reads the programs and gives the levels' to the search.
inline std::vector<Program> read_programs() {
    std::vector<Program> programs(word());

    for (auto& p : programs) {
        p.level = static_cast<int>(word());
        p.parts.resize(word());

        for (auto& part : p.parts) {
            part.base = word();
            part.bytes.resize(word());
            read_bytes(part.bytes.data(), part.bytes.size());

            if (p.level >= 0) {
                openrac_guest_add_level_program(
                    p.level, part.base, part.bytes.data(), part.bytes.size()
                );
            }
        }
    }

    return programs;
}

// Puts a program where its loader does, and makes it the loaded one.
inline void load(const Program& program, std::uint8_t* memory) {
    for (const auto& part : program.parts) {
        if (part.base + part.bytes.size() <= openrac_guest_ram_size) {
            std::memcpy(memory + part.base, part.bytes.data(), part.bytes.size());
        }
    }

    openrac_guest_set_overlay(program.level);
}

}  // namespace proof
