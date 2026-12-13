// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The developer tools' switches, once a vertical blank (docs/port/DEBUGGING.md, Going anywhere):
// what the hero is given, kept alive, or moved to, and the check that a scripted run has not stuck.
// What they do in a game is that game's (openrac_game_tools, game_host.h); a game that installs
// nothing has none of them but the stuck check and the state dump. Frames count from control, as
// OPENRAC_PRESS's c entries do, so the same script means the same moment in every run.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "common/crash.h"
#include "common/env.h"
#include "common/log.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"
#include "program/program.h"

#ifdef OPENRAC_FRONTEND
#include "frontend.h"
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#if !defined(_WIN32)
#include <csignal>
#include <pthread.h>
#endif

namespace openrac::program {
namespace {

// How long a teleport is held: a shorter write was undone by the game on rac1's Novalis
// (RAC1_PAL_TESTING.md, section 4).
constexpr int kTeleportHold = 10;

// The value of a variable, as a string that ends in a NUL (sscanf and fopen want one).
std::optional<std::string> env_string(env::Var var) {
    const std::optional<std::string_view> found = env::value(var);

    return found ? std::optional<std::string>(std::string(*found)) : std::nullopt;
}

// The frames since the player got control, or -1 before and without a window.
std::int64_t since_control() {
#ifdef OPENRAC_FRONTEND
    return g_window ? frontend::since_control() : -1;
#else
    return -1;
#endif
}

// Returns the game's tools (game_host.h), or null when the game installs none.
const openrac_game_tools* tools() {
    return openrac_game_tools_host;
}

// The word the unlock options ask the game's give tool for: "all", "weapons" or "gadgets".
const char* unlock_word() {
    // Both options give "all".
    if (g_options.unlock_all_weapons && g_options.unlock_all_gadgets) {
        return "all";
    }

    // Otherwise the one asked for.
    return g_options.unlock_all_weapons ? "weapons" : "gadgets";
}

// Gives the hero every weapon, gadget or both once, as --unlock-all-weapons and
// --unlock-all-gadgets ask, when the player first has control.
void apply_unlocks(std::int64_t since) {
    static bool done = false;

    // The unlock is given once, and only when an option asked for it.
    if (done || (!g_options.unlock_all_weapons && !g_options.unlock_all_gadgets)) {
        return;
    }

    const auto* play = openrac_game_play_host;
    std::int32_t level = -1;

    // Without a window there is no control count, so the playing phase stands in for control.
    if (since < 0
        && (g_window || !play || !play->phase
            || play->phase(&level) != OPENRAC_GAME_PHASE_PLAYING)) {
        return;
    }

    done = true;
    const char* what = unlock_word();
    // A game without a give tool counts as -1, the same as a word it does not know.
    const int changed = tools() && tools()->give ? tools()->give(what) : -1;

    // A negative count means the game has no such unlock.
    if (changed < 0) {
        log::warn("This game cannot unlock {} from the command line", what);
    } else {
        log::info("Inventory unlock: {}, {} items granted", what, changed);
    }
}

// OPENRAC_GIVE=WHAT[@FRAME],...: each entry once, FRAME frames after control (0 by default).
void apply_give(std::int64_t since) {
    static const std::optional<std::string> script = env_string(env::Var::Give);
    static std::uint64_t done = 0;  // a bit per entry, the first 64

    // Nothing to give before control, or in a game with no give tool.
    if (!script || since < 0 || tools() == nullptr || tools()->give == nullptr) {
        return;
    }

    std::string_view rest = *script;

    // The entries are read in order; only the first 64 have a bit in `done`.
    for (unsigned entry = 0; !rest.empty() && entry < 64; ++entry) {
        const std::size_t comma = rest.find(',');
        const std::string_view item = rest.substr(0, comma);

        // The last entry has no comma after it.
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        const std::size_t at = item.find('@');

        // An entry with no @FRAME is given at control, frame 0.
        const long frame = at == std::string_view::npos
                               ? 0
                               : std::strtol(std::string(item.substr(at + 1)).c_str(), nullptr, 10);

        // An entry is given once, and not before its frame.
        if ((done >> entry & 1u) != 0 || since < frame) {
            continue;
        }

        done |= std::uint64_t{1} << entry;
        const std::string what(item.substr(0, at));
        const int changed = tools()->give(what.c_str());

        // A negative count means the game has nothing of that name.
        if (changed < 0) {
            log::warn("OPENRAC_GIVE: this game has no {}", what);
        } else {
            log::info(
                "OPENRAC_GIVE: {}, {} changed, {} frames after control", what, changed, since
            );
        }
    }
}

// OPENRAC_TELEPORT=FRAME:X:Y:Z,...: the hero held there kTeleportHold frames, from FRAME frames
// after control.
void apply_teleports(std::int64_t since) {
    static const std::optional<std::string> script = env_string(env::Var::Teleport);

    // Nothing to move before control, or in a game with no teleport tool.
    if (!script || since < 0 || tools() == nullptr || tools()->teleport == nullptr) {
        return;
    }

    // Each entry is FRAME:X:Y:Z, the entries split by commas; the loop ends after the last one.
    for (const char* at = script->c_str(); at && *at;) {
        long frame = 0;
        float xyz[3]{};

        // An entry that is not four numbers is skipped; the hero is held only inside its frames.
        if (std::sscanf(at, "%ld:%f:%f:%f", &frame, &xyz[0], &xyz[1], &xyz[2]) == 4
            && since >= frame && since < frame + kTeleportHold) {
            tools()->teleport(xyz);
        }

        at = std::strchr(at, ',');
        // No comma left: this was the last entry.
        at = at ? at + 1 : nullptr;
    }
}

// ---- OPENRAC_STUCK=SECONDS[:FRAMES] ----

// What the watch over the blanks shares with its thread and with on_stuck.
struct StuckWatch {
    // The time of the last vertical blank, on the clock of steady_clock, in milliseconds.
    std::atomic<std::int64_t> last_blank{0};
    // The seconds with no vertical blank before the run counts as stuck; 0 until OPENRAC_STUCK is
    // read.
    long seconds = 0;
#if !defined(_WIN32)
    // The game's thread, which the watcher signals so that the report's backtrace is the game's.
    pthread_t game_thread{};
#endif
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by on_stuck, a signal handler that carries no pointer, and by the watcher thread; constinit and lock-free (11.4)
constinit StuckWatch g_stuck;

// Returns the steady clock's time in milliseconds.
std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

#if !defined(_WIN32)
// On the game's thread, wherever it spins: the report's backtrace is the function that does.
void on_stuck(int) {
    crash::Text reason;

    reason.str("stuck: no vertical blank for ").dec(g_stuck.seconds).str(" seconds");
    crash::report(reason.c_str(), crash::Kind::Fatal);
    // Exit code 4 marks a run that stuck, here and in check_progress (assumed).
    std::_Exit(4);
}
#endif

// Starts the watch over the blanks, once, from the game's thread. A pause (F5) holds the game
// inside a blank, which looks the same: the switch is for scripted runs.
void watch_blanks() {
#if !defined(_WIN32)
    g_stuck.game_thread = pthread_self();
    // SIGUSR2 runs on_stuck on the game's thread; on the alternate stack, which a spin may need.
    struct sigaction action{};
    action.sa_handler = on_stuck;
    action.sa_flags = SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    sigaction(SIGUSR2, &action, nullptr);
    // The watcher thread checks the blanks twice a second and ends after it signals the game once.
    std::thread([] {
        // Ends when it has signalled the game, which then ends the program.
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            // No blank for the set seconds (in ms) means the game is stuck.
            if (now_ms() - g_stuck.last_blank.load() > g_stuck.seconds * 1000) {
                pthread_kill(g_stuck.game_thread, SIGUSR2);
                return;
            }
        }
    }).detach();
#else
    // Windows: no signal to the game's thread, so its stack is sampled from outside, a few times
    // (module offsets; llvm-symbolizer with the PDB names them), and the run ends.
    static HANDLE game_thread;

    DuplicateHandle(
        GetCurrentProcess(),
        GetCurrentThread(),
        GetCurrentProcess(),
        &game_thread,
        0,
        FALSE,
        DUPLICATE_SAME_ACCESS
    );
    std::thread([] {
        // The watcher checks every half second and ends only by exiting the program after the stack
        // samples.
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            // A vertical blank within the set seconds means the game is not stuck: check again.
            if (now_ms() - g_stuck.last_blank.load() <= g_stuck.seconds * 1000) {
                continue;
            }
            const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
            std::fprintf(
                stderr,
                "[error] stuck: no vertical blank for %ld seconds; samples of the game's stack "
                "(module base %llx)\n",
                g_stuck.seconds,
                static_cast<unsigned long long>(base)
            );

            // The game's stack is sampled six times, 37 ms apart, with its thread stopped while it
            // is read.
            for (int sample = 0; sample < 6; ++sample) {
                SuspendThread(game_thread);
                CONTEXT context{};
                context.ContextFlags = CONTEXT_FULL;
                GetThreadContext(game_thread, &context);
                std::fprintf(stderr, "[error] stuck sample %d:", sample);

                // One frame is walked up per round, to 24 frames or until there is no caller (a
                // zero address).
                for (int depth = 0; depth < 24 && context.Rip != 0; ++depth) {
                    std::fprintf(
                        stderr, " +%llx", static_cast<unsigned long long>(context.Rip - base)
                    );
                    DWORD64 image = 0;
                    PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr);

                    // An address with no unwind data: its return address is the top of the stack,
                    // so take it from there.
                    if (entry == nullptr) {
                        context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
                        context.Rsp += 8;
                        continue;
                    }
                    void* handler_data = nullptr;
                    DWORD64 frame = 0;
                    RtlVirtualUnwind(
                        UNW_FLAG_NHANDLER,
                        image,
                        context.Rip,
                        entry,
                        &context,
                        &handler_data,
                        &frame,
                        nullptr
                    );
                }
                std::fprintf(stderr, "\n");
                ResumeThread(game_thread);
                std::this_thread::sleep_for(std::chrono::milliseconds(37));
            }
            std::fflush(stderr);
            std::_Exit(4);
        }
    }).detach();
#endif
}

// A stuck run: the tick goes on but the game does not (a load that waits for what no stub ever
// sets). FRAMES window frames with no new level and no control.
void check_progress(int level, std::int64_t since, long frames) {
    // -2 is never a level, so the first call starts a new count.
    static int seen_level = -2;
    static long seen_at = 0;

    // A new level starts the count again.
    if (level != seen_level) {
        seen_level = level;
        seen_at = g_frame;
    }

    // FRAMES frames in one level with no control is a stuck load (0 switches this check off).
    if (frames > 0 && since < 0 && g_frame - seen_at > frames) {
        const std::string reason = std::format(
            "stuck: {} frames with no control in {}",
            g_frame - seen_at,
            openrac_game_level_name(level)
        );
        crash::report(reason.c_str(), crash::Kind::Fatal);
        // The same exit code as on_stuck: the run stuck.
        std::_Exit(4);
    }
}

// Checks OPENRAC_STUCK=SECONDS[:FRAMES] once a blank: starts the watch at the first call, then
// notes this blank and the progress.
void check_stuck(int level, std::int64_t since) {
    static const std::optional<std::string> script = env_string(env::Var::Stuck);
    static long frames = 0;

    // No OPENRAC_STUCK: no check.
    if (!script) {
        return;
    }

    // The first call reads the switch and starts the watch; at least one second.
    if (g_stuck.seconds == 0) {
        g_stuck.seconds = std::max(1l, std::strtol(script->c_str(), nullptr, 10));
        const std::size_t colon = script->find(':');

        frames =
            // FRAMES is optional; without it the progress check is off.
            colon == std::string::npos ? 0 : std::strtol(script->c_str() + colon + 1, nullptr, 10);
        g_stuck.last_blank = now_ms();
        watch_blanks();
    }

    g_stuck.last_blank = now_ms();
    check_progress(level, since, frames);
}

// Adds the game mode to the state dump `json`, when the game can say it.
void append_mode(std::string& json) {
    std::uint32_t mode = 0;

    // The game mode is in the dump only when the game can say it.
    if (openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0) {
        json += std::format(",\"mode\":{}", mode);
    }
}

// Adds the hero's place, rotation and state to the state dump `json`, when the game can say them.
void append_hero(std::string& json) {
    float position[3]{};
    float rotation[3]{};
    std::int32_t state = 0;

    // The hero is in the dump only when the game can say where it is.
    if (openrac_game_hero != nullptr && openrac_game_hero(position, rotation, &state) != 0) {
        json += std::format(
            ",\"hero\":{{\"position\":[{},{},{}],\"rotation\":[{},{},{}],\"state\":{}}}",
            position[0],
            position[1],
            position[2],
            rotation[0],
            rotation[1],
            rotation[2],
            state
        );
    }
}

// Adds the game's own members to the state dump `json`, when it has a writer for them.
void append_game_members(std::string& json) {
    // The game's own members of the dump, as JSON members, when it has a writer for them.
    if (tools() != nullptr && tools()->state_json != nullptr) {
        // Room for the game's members, which it writes at most this many bytes of, with the end.
        static char members[8192];

        // The writer returns the length it wrote; 0 adds nothing.
        if (tools()->state_json(members, sizeof members) > 0) {
            json += ",";
            json += members;
        }
    }
}

// Writes the state dump `json` to `path`, a view of env.h's value.
void write_dump(std::string_view path, const std::string& json) {
    // A dump that cannot be written is logged and the run goes on.
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage,cppcoreguidelines-owning-memory): env.h's value ends in a NUL (env.h, value); closed two lines down
    if (std::FILE* f = std::fopen(path.data(), "w")) {
        std::fwrite(json.data(), 1, json.size(), f);
        std::fclose(f);  // NOLINT(cppcoreguidelines-owning-memory): opened above
    } else {
        log::warn("OPENRAC_STATE_DUMP: cannot write {}", path);
    }
}

}  // namespace

void run_tools() {
    const std::int64_t since = since_control();
    const int level = openrac_game_loaded_overlay();

    runtime::rearm_soft_faults();
    check_stuck(level, since);
    apply_unlocks(since);
    apply_give(since);
    apply_teleports(since);

    // The heal and scene skips are the game's tools; a game with none has neither.
    if (tools() != nullptr) {
        static const bool invincible = env::flag(env::Var::Invincible);
        static const bool skip_scenes = env::flag(env::Var::SkipScenes);

        // OPENRAC_INVINCIBLE heals the hero every blank.
        if (invincible && tools()->heal != nullptr) {
            tools()->heal();
        }

        // OPENRAC_SKIP_SCENES ends each cutscene as it starts.
        if (skip_scenes && tools()->end_scene != nullptr) {
            tools()->end_scene();
        }
    }
}

void write_state_dump() {
    // A view of env.h's values, which outlive the exit handlers: finish() writes the last dump at
    // exit, after the destructor of a static copy made here at the first periodic dump had run.
    const std::optional<std::string_view> path = env::value(env::Var::StateDump);

    // No OPENRAC_STATE_DUMP, no dump.
    if (!path || path->empty()) {
        return;
    }

    const int level = openrac_game_loaded_overlay();

    std::string json = std::format(
        "{{\"game\":\"{}\",\"frame\":{},\"level\":{},\"level_name\":\"{}\",\"since_control\":{}",
        openrac_game.id,
        g_frame,
        level,
        openrac_game_level_name(level),
        since_control()
    );

    append_mode(json);
    append_hero(json);
    append_game_members(json);
#ifdef OPENRAC_FRONTEND
    // The walk state exists only with a window.
    if (g_window) {
        json += ",\"walk\":" + frontend::walk_state();
    }
#endif
    json += "}\n";
    write_dump(*path, json);
}

}  // namespace openrac::program
