// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Local Windows symbols, initialized before installing crash handlers or starting workers. The
// names come from the build's own PDB beside the executable, through DbgHelp. No symbol server is
// used and nothing is downloaded. Only built on Windows (crash_symbols.cpp is empty elsewhere).

#pragma once

#include <cstdint>

namespace openrac::crash::symbols {
// Where an address is in the source, as far as the PDB says. Fixed-size fields, so filling one
// allocates nothing.
struct Location {
    char function[256]{};            // The function's name, cut to fit; empty when unknown.
    char file[128]{};                // The file's name, folders removed; empty if unknown.
    std::uint32_t line = 0;          // The source line; 0 when unknown.
    std::uint64_t displacement = 0;  // Bytes from the function's start to the address.
};

// Loads the executable's local PDB and verifies a known function and line. Idempotent;
// setup may allocate, so call only during startup, never from a fault handler.
void initialize();
// Returns a short line saying how the startup check went, or "not checked" before initialize().
// Holds no symbol data or paths. The text stays valid until the process exits.
const char* status();
// Looks up `address` with Windows DbgHelp, using the session prepared by initialize(), and fills
// `out`. True when a function name or a source line was found; `out` is cleared first either way.
// DbgHelp is not async-signal-safe, so this is best-effort from a fault handler.
bool locate(std::uintptr_t address, Location& out);
}  // namespace openrac::crash::symbols
