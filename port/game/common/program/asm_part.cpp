// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The part of a game built from the player's disc (port/tools/hostgen/asmext.py): the functions
// the decompilation still has only in assembly, translated from the disc's own programs where the
// player is (an installed launcher, Android) instead of in the port's build. The build calls each
// through a slot; the part's openrac_asm_register fills them. Loaded before the game runs, from
// --asm-part, or <data>/asm-part/<program>.<so|dylib|dll> where the launcher builds it.

#include "openrac/asm_part.h"

#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>

#include "common/log.h"
#include "mod_library.h"
#include "openrac/guest.h"
#include "program/options.h"
#include "program/program.h"

namespace fs = std::filesystem;

namespace {

// Returns where the launcher builds the part: <data>/asm-part/lib<program>-part, with the
// platform's library suffix.
fs::path default_part(const openrac::program::Options& o) {
#if defined(_WIN32)
    const char* suffix = ".dll";
#elif defined(__APPLE__)
    const char* suffix = ".dylib";
#else
    const char* suffix = ".so";
#endif

    return o.data / "asm-part" / ("lib" + openrac::program::program_name() + "-part" + suffix);
}

// True once a part has registered its functions. Written before the game runs, then only read.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by openrac_asm_external, a C entry point that carries no pointer (11.4)
constinit bool g_loaded = false;

// Whether this program calls functions through slots a part fills (cmake/Games.cmake).
#if defined(OPENRAC_ASM_PART_SLOTS)
constexpr bool kHasSlots = true;
#else
constexpr bool kHasSlots = false;
#endif

}  // namespace

namespace openrac::program {

namespace {

// Opens the part at `path` and has it register its functions; returns how many it registered.
// Ends the program when the part does not load, is not a part, or does not fit this game.
int register_part(const fs::path& path) {
    std::string error;
    void* library = mods::library::open(path, error);

    // A part that is there but does not load stops the program: its slots would stay empty.
    if (library == nullptr) {
        log::fatalf(
            "the part of the game built from your disc ({}) does not load: {}", path.string(), error
        );
    }

    using Register = int (*)();
    auto entry = reinterpret_cast<Register>(mods::library::symbol(library, "openrac_asm_register"));

    // A library with no register function is some other library.
    if (entry == nullptr) {
        log::fatalf(
            "{} is not a part of the game built from a disc (no openrac_asm_register)",
            path.string()
        );
    }

    const int count = entry();

    // A negative count is the part saying it needs what this program does not have.
    if (count < 0) {
        log::fatalf(
            "{} does not fit this game (it asks for what the game does not have): set the "
            "game up from your disc again in the launcher",
            path.string()
        );
    }

    return count;
}

}  // namespace

void load_asm_part(const Options& o) {
    const bool named = !o.asm_part.empty();

    // Built with the disc, or with no assembly at all: nothing is called through a slot, and a
    // part left in the data folder (another build's) is not this one's.
    if (!kHasSlots) {
        // Only a part the player named is worth a warning; a default one is quietly left alone.
        if (named) {
            log::warn(
                "--asm-part {}: this build has the whole game in it, so the part is not loaded",
                o.asm_part.string()
            );
        }

        return;
    }

    const fs::path path = named ? o.asm_part : default_part(o);
    std::error_code ec;

    // With no part the game runs until it calls a slot, which then stops it with the reason.
    if (!fs::is_regular_file(path, ec)) {
        // A part the player named must be there.
        if (named) {
            log::fatalf("--asm-part {}: no such file", path.string());
        }

        return;
    }

    const int count = register_part(path);

    g_loaded = true;
    log::header(std::format("disc part {} ({} functions)", path.filename().string(), count));
}

}  // namespace openrac::program

// A function of the part, called through its slot (asmext.trampoline): the slot, or a stop that
// says what is missing when the part was never built or loaded.
extern "C" void* openrac_asm_external(void* fn, const char* name) {
    // An empty slot: the part never filled it, so the function cannot run.
    if (fn == nullptr) {
        openrac::log::fatalf(
            "{} is in the part of the game built from your disc, which is {}: set the game up from "
            "your disc again in the launcher",
            name,
            g_loaded ? "too old for this game" : "not there"
        );
    }

    return fn;
}

// Where the runtime's globals are, for a part on Android, where they are the game's own
// (guest.h OPENRAC_PART_GLOBALS).
extern "C" void* openrac_asm_global(const char* name) {
// One check a global: its name with the openrac_ prefix gives its address.
#define OPENRAC_PART_ADDRESS(type, field)                                                          \
    if (std::strcmp(name, "openrac_" #field) == 0) {                                               \
        return static_cast<void*>(&openrac_##field);                                               \
    }
    OPENRAC_PART_GLOBALS(OPENRAC_PART_ADDRESS)
#undef OPENRAC_PART_ADDRESS

    return nullptr;
}
