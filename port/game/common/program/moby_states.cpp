// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The --moby-states run (program/moby_states.h): it counts the ticks the asked level has run,
// then writes its placed mobys to the file in the format of docs/port/MOBY_STATES.md and ends the
// program.

#include "program/moby_states.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

#include "common/log.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

namespace openrac::program::moby_states {
namespace {

// The asked run: where its states go and how far it has got. Only the game's thread touches it.
struct Run {
    // The file the states go to; empty when no run asked for them.
    std::filesystem::path out;
    // The ticks the level runs before its mobys are written; at least 1 once asked for.
    long ticks = 0;
    // Ticks the level has run so far, and ticks waited for it.
    long in_level = 0;
    long waited = 0;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): moby_states.h's free functions carry no state pointer (11.4)
Run g_run;

// A level that never comes (a wrong number, a broken file) ends the run after this many ticks.
// Two minutes of the game's 60 ticks a second (assumed: the NTSC rate).
constexpr long kMostWait = 60L * 60L * 2L;

// A moby's flags, the values of the mods' interface (OPENRAC_MOBY_PLACED, _DEAD and _HIDDEN in
// sdk/include/openrac/openrac_mod.h).
constexpr std::uint32_t kPlaced = 0x4u;
constexpr std::uint32_t kDead = 0x10u;
constexpr std::uint32_t kHidden = 0x40u;

// A coordinate as JSON can hold it (a dead moby's may be anything).
float finite(float v) {
    return std::isfinite(v) ? v : 0.0f;
}

// Writes `mobys`, the level's placed ones only, to the asked file as JSON. Ends the program with
// 1 when the file cannot be written.
void write(const std::vector<openrac_game_moby_state>& mobys) {
    std::ofstream out(g_run.out, std::ios::binary | std::ios::trunc);

    out << "{\"format\": 1, \"game\": \"" << openrac_game.id
        << "\", \"level\": " << openrac_game_start_level << ", \"ticks\": " << g_run.ticks
        << ", \"mobys\": [";
    bool first = true;

    // One JSON object a moby, comma-separated, each on its own line.
    for (const openrac_game_moby_state& m : mobys) {
        // Only the level's own mobys, by their record: the editor places those.
        if (!(m.flags & kPlaced) || m.key < 0) {
            continue;
        }

        out << (first ? "\n" : ",\n") << "  {\"key\": " << m.key << ", \"class\": " << m.oclass
            << ", \"state\": " << m.state << ", \"hidden\": " << ((m.flags & kHidden) ? 1 : 0)
            << ", \"dead\": " << ((m.flags & kDead) ? 1 : 0) << ", \"pos\": ["
            << finite(m.position[0]) << ", " << finite(m.position[1]) << ", "
            << finite(m.position[2]) << "]}";
        first = false;
    }

    out << "\n]}\n";

    // A file the editor cannot read must not look like a finished run.
    if (!out) {
        log::error("--moby-states: cannot write {}", g_run.out.string());
        std::exit(1);
    }
}

}  // namespace

void request(const std::filesystem::path& out, long ticks) {
    g_run.out = out;
    // A run of no ticks still runs one, so the mobys have started.
    g_run.ticks = ticks < 1 ? 1 : ticks;
}

bool requested() {
    return !g_run.out.empty();
}

void tick() {
    // No run asked for the states.
    if (g_run.out.empty()) {
        return;
    }

    const openrac_game_play* play = openrac_game_play_host;
    // The level asked for, loaded and holding its mobys: its ticks count from here.
    std::vector<openrac_game_moby_state> mobys;

    // Room for 4096 mobys (assumed to hold every level's), cut to the count the game fills in.
    if (play != nullptr && play->mobys != nullptr
        && openrac_game_loaded_overlay() == openrac_game_start_level) {
        mobys.resize(4096);
        mobys.resize(static_cast<std::size_t>(play->mobys(mobys.data(), 4096)));
    }

    // The level is not there yet: wait for it, a tick at a time.
    if (mobys.empty()) {
        // A level that never comes ends the run as a failure.
        if (++g_run.waited > kMostWait) {
            log::error("--moby-states: level {} never came", openrac_game_start_level);
            std::exit(1);
        }

        return;
    }

    // The level has not run the asked ticks yet.
    if (++g_run.in_level < g_run.ticks) {
        return;
    }

    write(mobys);
    log::info("--moby-states: {} after {} ticks", g_run.out.string(), g_run.ticks);
    std::exit(0);
}

}  // namespace openrac::program::moby_states
