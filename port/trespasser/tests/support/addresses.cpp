// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * The test program of address_proof.py: asks the runtime (runtime/guest.cpp) where addresses go.
 *
 * Reads the questions from the file argv[1] and writes one 32-bit answer for each to argv[2]. All
 * numbers are 32-bit words; address_proof.py's `questions_file` has the layout. The functions'
 * host addresses are made up: nothing is called.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "programs.h"

namespace {

using proof::word;

// What a question asks for (address_proof.py's KINDS).
enum Kind : std::uint32_t {
    kData,
    kCode,
    kDataInCopy,
    kCodeInCopy,
    kCodeFormed
};

// Registers every program's functions. A function is a number: the same one in two tables is the
// same host function.
void read_tables() {
    static std::vector<std::string> names;
    static std::vector<std::vector<openrac_fn_entry>> tables;
    const std::uint32_t count = word();
    names.reserve(count);

    // The search compares the names' addresses: they must stay where they are.
    for (std::uint32_t i = 0; i < count; ++i) {
        names.push_back("f" + std::to_string(i));
    }

    tables.resize(word());

    for (auto& table : tables) {
        const int overlay = static_cast<int>(word());
        const std::uint32_t entries = word();

        for (std::uint32_t i = 0; i < entries; ++i) {
            const std::uint32_t address = word(), function = word();
            const std::uintptr_t host = 0x10000 + 16 * static_cast<std::uintptr_t>(function);
            table.push_back(
                {address, reinterpret_cast<openrac_host_fn>(host), names[function].c_str()}
            );
        }

        openrac_guest_register(overlay, table.data(), table.size());
    }

    static std::vector<openrac_level_copy> copies(word());

    for (auto& c : copies) {
        c.level = static_cast<int>(word());
        c.address = word();
        c.from = static_cast<int>(word());
        c.from_address = word();
    }

    if (!copies.empty()) {
        openrac_guest_add_level_copies(copies.data(), copies.size());
    }
}

// Reads one question and answers it.
std::uint32_t answer() {
    const std::uint32_t kind = word();
    const int from = static_cast<int>(word());
    const std::uint32_t address = word(), canon = word(), size = word(), self = word();

    switch (kind) {
        case kData:
            return from < 0 ? OPENRAC_DATA(address) : OPENRAC_LDATA(from, address);
        case kCode:
            return from < 0 ? OPENRAC_CODE(address) : OPENRAC_LCODE(from, address);
        case kDataInCopy:
            return openrac_data_in_copy(from, canon, size, self, address);
        case kCodeInCopy:
            return openrac_code_in_copy(from, canon, size, self, address);
        case kCodeFormed: {
            const gaddr fallback = from < 0 ? OPENRAC_CODE(address) : OPENRAC_LCODE(from, address);
            return openrac_code_formed(from, canon, size, self, address, fallback);
        }
        default:
            std::fprintf(stderr, "addresses: no question of kind %u\n", kind);
            std::exit(2);
    }
}

}  // namespace

int main(int argc, char** argv) {
    // The two files.
    if (argc != 3 || (proof::g_in = std::fopen(argv[1], "rb")) == nullptr) {
        std::fprintf(stderr, "usage: addresses QUESTIONS ANSWERS\n");
        return 2;
    }

    std::FILE* out = std::fopen(argv[2], "wb");

    if (out == nullptr) {
        return 2;
    }

    openrac::runtime::Memory::create();
    proof::read_setup();
    read_tables();
    const std::vector<proof::Program> programs = proof::read_programs();

    // Each program is loaded in turn and asked its own questions.
    for (const auto& p : programs) {
        proof::load(p, openrac_guest_base);

        for (std::uint32_t left = word(); left != 0; --left) {
            const std::uint32_t reply = answer();
            std::fwrite(&reply, sizeof reply, 1, out);
        }
    }

    return std::fclose(out) == 0 ? 0 : 2;
}
