// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game fixes of fixes.h: the flags behind the generated table, and openrac_game_fix, the C
// entry the game's code asks for a flag through.

#include "fixes.h"

#include <cstring>

#include "common/c_boundary.h"
#include "common/log.h"

namespace openrac::fixes {

// The generated table (cmake/Differences.cmake): kTableCount entries; kTable has at least one, a
// blank one when the game has no fixes.
extern const Fix kTable[];
extern const int kTableCount;

namespace {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the fixes' free functions carry no state pointer (11.4)

// Each fix's flag, 1 for on; written by settings and read by the game's code through flag(). Not
// guarded: the threads that touch it are not checked here (assumed one thread at a time).
unsigned char g_on[kMax];
// True once the flags hold their defaults or the settings file's values; same threads as g_on.
bool g_ready = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The defaults, the first time anything asks (before settings::load, or without settings at all:
// a program without a window).
void ready() {
    // Only the first call fills the defaults, so a value settings already set stays.
    if (!g_ready) {
        g_ready = true;
        reset();
    }
}

}  // namespace

int count() {
    // A table longer than the flags is cut at kMax.
    return kTableCount < kMax ? kTableCount : kMax;
}

const Fix& fix(int index) {
    // An index out of range reads the first row, which always exists, instead of past the table.
    return kTable[index >= 0 && index < count() ? index : 0];
}

int find(const char* key) {
    // No key matches no fix.
    if (key == nullptr) {
        return -1;
    }

    // The table holds at most kMax rows, so a search in order is cheap.
    for (int i = 0; i < count(); ++i) {
        // Keys match by their text, not their address.
        if (std::strcmp(kTable[i].key, key) == 0) {
            return i;
        }
    }

    return -1;
}

bool on(int index) {
    ready();
    return index >= 0 && index < count() && g_on[index] != 0;
}

void set(int index, bool on) {
    ready();

    // An index out of range has no flag to set, so the call does nothing.
    if (index >= 0 && index < count()) {
        g_on[index] = on ? 1 : 0;
    }
}

void reset() {
    g_ready = true;

    // Slots past the table's fixes are cleared too, so a stale flag never reads as on.
    for (int i = 0; i < kMax; ++i) {
        g_on[i] = i < count() && kTable[i].on ? 1 : 0;
    }
}

const unsigned char* flag(int index) {
    ready();
    // An index out of range has no flag, so the caller gets none.
    return index >= 0 && index < count() ? &g_on[index] : nullptr;
}

}  // namespace openrac::fixes

namespace {

// The flag of a key this disc's list does not have: the port's behaviour, always on.
constexpr unsigned char kAlwaysOn = 1;

// openrac_game_fix's body. A key the table does not have (a fix of another disc, or a typing
// mistake) is said once in the log.
const unsigned char* flag_by_key(const char* key) {
    const int index = openrac::fixes::find(key);

    // A fix of another disc, or a typing mistake, keeps the port's behaviour and is logged.
    if (index < 0) {
        openrac::log::warn(
            "game fix {} is not in this disc's list of differences: always on", key ? key : "(none)"
        );
        return &kAlwaysOn;
    }

    return openrac::fixes::flag(index);
}

}  // namespace

// game_host.h: a fix's flag by its key; always on for a key the table does not have. An exception
// is reported to the log and reads as such a key, always on: the caller reads the flag at once, so
// it gets no null (CODING_CONVENTIONS.md, section 13.4).
extern "C" const unsigned char* openrac_game_fix(const char* key) {
    return openrac::c_boundary::call("openrac_game_fix", &kAlwaysOn, [&] {
        return flag_by_key(key);
    });
}
