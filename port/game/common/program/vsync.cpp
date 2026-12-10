// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's vertical blank (program::end_game_tick, called by openrac_game_vsync in game_host.cpp):
// the end of each of the game's frames, where the program does its per-frame work. With a window
// the frame is drawn and paced to the display; without one it is only paced. Each frame also
// samples what a crash report says, runs the mods, logs the level and bolts the launcher reads,
// applies the debugging variables (OPENRAC_WRITE, _WATCH, _GUARD, _FPS, _HITCH, _CRASH_TEST,
// docs/port/DEBUGGING.md), and ends the program at --frames or when the window closes (finish,
// leave).

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/breadcrumbs.h"
#include "common/crash.h"
#include "common/env.h"
#include "common/log.h"
#include "common/precise_wait.h"
#include "common/stats.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/memory.h"
#include "openrac/sound_engine.h"
#include "program/control.h"
#include "program/moby_states.h"
#include "program/program.h"
#include "program/undrawn_ticks.h"

#ifdef OPENRAC_FRONTEND
#include "debug_overlay.h"
#include "frontend.h"
#include "platform/performance_hint.h"
#include "scene/moby_pose.h"
#endif

namespace openrac::program {
namespace {

// ---- Each frame's helpers ----

// Returns the value `var` was set to as a string of its own, or nothing when it is unset. For the
// reads below that hand the value to the C library (a script for sscanf, a file to write), which
// wants a string that ends in a NUL: env::value's view need not.
std::optional<std::string> env_string(env::Var var) {
    const std::optional<std::string_view> found = env::value(var);

    // An unset variable stays nothing, which differs from the empty string.
    if (!found) {
        return std::nullopt;
    }

    return std::string(*found);
}

// What a crash report says the game was doing (common/crash.h): sampled each frame.
void sample_state() {
    crash::GameState s;

    s.frame = g_frame;
    const int level = openrac_game_loaded_overlay();

    s.level = level == OPENRAC_OVERLAY_EXE ? -1 : level;

    // Each of these reads is the game's, and a game that has none leaves its part out.
    if (openrac_game_mode != nullptr) {
        s.has_mode = openrac_game_mode(&s.mode) != 0;
    }

    // The hero's place, when the game can say it.
    if (openrac_game_hero_position != nullptr) {
        s.has_hero = openrac_game_hero_position(s.hero) != 0;
    }

    // The camera's place, when the game can say it.
    if (openrac_game_camera_position != nullptr) {
        s.has_camera = openrac_game_camera_position(s.camera) != 0;
    }

    crash::set_state(s);
}

// [testing only] OPENRAC_CRASH_TEST=KIND:FRAME stops the program on purpose at that frame, to check
// the crash report: segv (an access to game memory that is not mapped), host (to a host address
// that is not), abort, fpe (a raised SIGFPE), fatal (log::fatal), trap (the game's trap).
void crash_test() {
    static const std::optional<std::string> test = env_string(env::Var::CrashTest);

    // Unset, no test is asked for.
    if (!test) {
        return;
    }

    char kind[16] = {};  // the kind's name, 15 letters at most and the end
    long frame = 0;

    // A value that does not parse, or another frame, does nothing now.
    if (std::sscanf(test->c_str(), "%15[a-z]:%ld", kind, &frame) < 1 || g_frame != frame) {
        return;
    }

    log::warn("OPENRAC_CRASH_TEST: stopping on purpose ({})", kind);
    const std::string k = kind;

    // Each kind fails in its own way; an unknown kind does nothing.
    if (k == "segv") {
        // 0x0F000000 is past the game's memory, so the access is not mapped (assumed).
        *static_cast<volatile std::uint32_t*>(G(0x0F000000u)) = 1;
    } else if (k == "host") {
        // Address 16 of the host is never mapped.
        *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(16)) = 1;
    } else if (k == "abort") {
        // The C library's abort.
        std::abort();
    } else if (k == "fpe") {
        // A floating-point signal, raised directly.
        std::raise(SIGFPE);
    } else if (k == "fatal") {
        // The log's own fatal error.
        log::fatalf("OPENRAC_CRASH_TEST: a fatal error on purpose");
    } else if (k == "trap") {
        // The path a failed assertion of the game takes.
        openrac_game_crash(
            "the game raised a trap (a failed assertion of its own): OPENRAC_CRASH_TEST"
        );
    }
}

// A game that sends no picture for this many ticks (20 seconds) is stuck in a wait of its own that
// never ends; a load sends none for a second or two at most.
constexpr long kStallTicks = 1200;

// The window keeps the last picture while the game sends none, so a game stuck in a wait looks
// frozen and leaves nothing in the log (rac1: a flight between planets that never ended). Once a
// stall, the log says so and names the host functions the wait is in, for a bug report to show
// which wait it was (on Windows as the module and its offset, for the build's PDB).
void report_stall(bool sent) {
    static long undrawn = 0;

    undrawn = sent ? 0 : undrawn + 1;

    // Said once a stall, on the tick it reaches the limit.
    if (undrawn != kStallTicks) {
        return;
    }

    const int level = openrac_game_loaded_overlay();
    std::uint32_t mode = 0;
    const bool has_mode = openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0;

    log::warn(
        "the game has sent no picture for {} ticks (level {}, game mode {}): it waits in",
        kStallTicks,
        level == OPENRAC_OVERLAY_EXE ? -1 : level,
        has_mode ? std::to_string(mode) : "-"
    );

    // The 14 callers nearest the wait, enough to name it.
    for (int depth = 0; depth < 14; ++depth) {
        // A C string: openrac_host_caller leaves "?" past the stack's end.
        char who[256] = "";

        openrac_host_caller(depth, who, sizeof(who));

        // A depth past the stack, or with no name, is left out.
        if (std::strcmp(who, "?") != 0 && who[0] != '\0') {
            log::warn("  {}", static_cast<const char*>(who));
        }
    }
}

// OPENRAC_REACH=FILE: the functions without C (and the zero-filled calls) this run reached, with
// their calls (guest.h, openrac_reach_site; port/tools/regress reach). Written at exit and every
// 600 frames, so a run that crashes still leaves most of it.
void write_reach() {
    // A view of env.h's values, which outlive the exit handlers (finish() calls this at exit).
    const std::optional<std::string_view> path = env::value(env::Var::Reach);

    // Only a run that names a file writes one; a failed write is warned about.
    if (path && !path->empty()
        && openrac_guest_write_reach(path->data(), openrac_game.id, g_frame) == 0) {
        log::warn("OPENRAC_REACH: cannot write {}", *path);
    }
}

// OPENRAC_WRITE=FRAME:ADDRESS:VALUE[:FRAMES],...: a 32-bit word written into the game's memory at
// each vertical blank from FRAME for FRAMES blanks (default 1), hexadecimal address and value; the
// old interpreter's --write, for getting somewhere directly (0x15EE84, the level being played, set
// around a new game's transition loads that level). cFRAME counts the window's frames from control
// instead, as OPENRAC_PRESS's c entries do (port/tools/regress: the same moment in every version).
void apply_writes() {
    static const std::optional<std::string> script = env_string(env::Var::Write);

    // Unset, nothing is written.
    if (!script) {
        return;
    }

    std::int64_t since = -1;
#ifdef OPENRAC_FRONTEND
    since = g_window ? frontend::since_control() : -1;
#endif
    // One comma-separated entry a pass, until the script ends.
    for (const char* at = script->c_str(); at && *at;) {
        unsigned long frame = 0, address = 0, value = 0, length = 1;
        const bool from_control = *at == 'c';
        // A c entry counts from control, which is -1 until control has begun.
        const std::int64_t now = from_control ? since : static_cast<std::int64_t>(g_frame);

        // An entry with at least FRAME, ADDRESS and VALUE writes while its frames last.
        if (std::sscanf(
                at + (from_control ? 1 : 0), "%lu:%lx:%lx:%lu", &frame, &address, &value, &length
            ) >= 3
            && now >= 0 && now >= static_cast<std::int64_t>(frame)
            && now < static_cast<std::int64_t>(frame + length)) {
            const std::uint32_t word = static_cast<std::uint32_t>(value);

            std::memcpy(G(static_cast<gaddr>(address)), &word, 4);
        }

        // The next entry follows a comma; with none, the script is done.
        at = std::strchr(at, ',');
        at = at ? at + 1 : nullptr;
    }
}

// When the game's work for the next tick began: the end of the wait before it (the clock's epoch
// before the first).
std::chrono::steady_clock::time_point g_tick_resumed{};

// The game's tick length, stretched by a mod's slow motion (time_stretch) and the overlay's
// [debug tools] (debug_overlay.h).
std::chrono::microseconds tick_period() {
    auto period = std::chrono::microseconds(1000000 / tick_rate());  // a second over the rate

    // The game's own slow motion, when it asks for one.
    if (openrac_game_tick_stretch > 1.0f) {
        period = std::chrono::microseconds(
            std::llround(static_cast<double>(period.count()) * openrac_game_tick_stretch)
        );
    }

    // A mod's slow motion (openrac_api.time_stretch): the same ticks, each lasting longer.
    if (const float stretch = mods::time_stretch(); stretch > 1.0f) {
        period =
            std::chrono::microseconds(std::llround(static_cast<double>(period.count()) * stretch));
    }
#ifdef OPENRAC_FRONTEND
    // The overlay's slow motion needs the window it lives in.
    if (g_window) {
        period = std::chrono::microseconds(
            std::llround(
                static_cast<double>(period.count()) * frontend::debug_overlay::tick_stretch()
            )
        );
    }
#endif

    return period;
}

}  // namespace

// ---- The clock and the end ----

namespace {
// When the program started (static initialisation), for the frame rate finish() logs.
const std::chrono::steady_clock::time_point g_started = std::chrono::steady_clock::now();
}  // namespace

int tick_rate() {
    // The game's own rate where its code has one built in (Going Commando's PAL counts in fiftieths:
    // its 1.2x steps and 1/50 s constants); otherwise 60, a PAL game being kept in its own 60 Hz mode.
    return openrac_game.tick_rate == 50 ? 50 : 60;
}

void finish() {
    write_reach();
    write_state_dump();
    openrac_guest_report_missing();
    // Frames a second since the program started, load times included: how fast a scripted run
    // (OPENRAC_UNCAPPED, OPENRAC_NO_RENDER) plays.
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - g_started).count();
    log::info("{} frames, {:.0f} a second", g_frame, seconds > 0.0 ? g_frame / seconds : 0.0);
}

#ifdef OPENRAC_FRONTEND
[[noreturn]] void leave() {
    // The sound's stream goes before the window, whose end is SDL's (Platform: SDL_Quit). Left to
    // the exit, its destructor freed the stream into SDL's freed state: the heap was corrupted
    // and the program faulted on its way out.
    close_sound();

    // Join rendering while the window, profiler and GPU owners still exist.
    if (g_window) {
        frontend::close();
    }
#if defined(__ANDROID__)
    finish();
    stats::close_dump();
    openrac_sound_stop_readers();
    std::_Exit(0);
#else
    // The threads reading a track are stopped first, while the globals they use are still
    // there: a reader that is still working when the program exits is a crash at quit.
    openrac_sound_stop_readers();
    std::exit(0);
#endif
}
#endif

// ---- The vertical blank ----

// The game's own 50/60 Hz choice kept at 60 Hz, as options_menu::update does with a window. Without
// one, a PAL game stayed at 50 Hz: it read the 50 Hz copy of each level, which edited levels do not
// replace, and counted its time in fiftieths.
static void keep_sixty_hz() {
    const openrac_front_end* fe = openrac_game_front_end;

    // Only a game with the choice has it set back, and only when it reads 50 Hz.
    if (fe != nullptr && fe->video_mode != 0 && GREF(std::uint8_t, fe->video_mode) != 0) {
        GREF(std::uint8_t, fe->video_mode) = 0;
    }
}

int end_game_tick() {
    // The game's work for this tick, for OPENRAC_MOTION_LOG: from the end of the last wait to here.
    const double tick_work =
        g_tick_resumed.time_since_epoch().count() == 0
            ? 0.0
            : std::chrono::duration<double>(std::chrono::steady_clock::now() - g_tick_resumed)
                  .count();
    const auto entered = std::chrono::steady_clock::now();
    double entered_late = 0.0, set_late = 0.0;  // after the tick's due time (OPENRAC_MOTION_LOG)

    crash::breadcrumb(
        crash::BreadcrumbThread::Main, "game tick yielded", g_frame, crash::BreadcrumbValue::Tick
    );
    // [debug tools] The game's own code stops here and goes on when this returns: its time is the
    // tick's (common/stats.h). The tick's frame of measurements begins.
    stats::game_yielded();
    // Render snapshots own their values, so next-tick writes precede the overlapping CPU capture.
    apply_writes();
    keep_sixty_hz();
    // A blank with no display list sent since the last one: the game drew nothing new into the
    // chip, and the console's screen shows the picture it showed. Waiting on a load the game sends
    // nothing (rac1: DoSpaceTransition's waits after the flight, the whole load once Start skipped
    // it), and the list buffers the window would read again are the old program's, which the load
    // writes over: drawn, they came out as flat red planes and lines over the stars. Before the
    // game's first list there is no picture to keep.
    static bool sent_once = false;
    const bool sent = !g_vsync_since_kick;
    const bool keep_unsent = !sent && sent_once;

    sent_once = sent_once || sent;
    // A blank a send makes inside a picture the game said spans its sends draws nothing; the one
    // that ends the picture draws the lists sent before its last too (program/picture_lists.h).
    const bool within_picture = g_send_within_picture;
    const std::uint32_t chain = g_chain;

    const std::vector<std::uint32_t> earlier =
        within_picture ? std::vector<std::uint32_t>{} : g_picture_lists.take(chain);
#ifdef OPENRAC_FRONTEND
    const std::uint32_t draws = g_reports_draws ? g_draws : ~0u;
    bool keep = false;

    // Only the window reads the game's memory for a picture.
    if (g_window) {
        const auto* ram = runtime::Memory::get().base();
        const std::span<const std::uint8_t> memory(ram, runtime::Memory::get().ram_size());

        // Imported moby classes live past RAM (rac1/host/foreign_class.c): poses read them there.
        scene::set_moby_class_region({ram + GUEST_PORT_LOW, GUEST_PORT_LOW_SIZE}, GUEST_PORT_LOW);
        // Undrawn ticks preserve the last picture, including ticks between a picture's lists.
        static UndrawnTicks undrawn;
        const bool in_level = openrac_game_loaded_overlay() != OPENRAC_OVERLAY_EXE;

        keep = !within_picture && undrawn.keep(g_reports_draws, draws, in_level);
        const bool capture = !within_picture && !keep_unsent && !keep;

        // A new picture is captured now; a closed window ends the program.
        if (capture && !frontend::prepare_frame(memory, chain, earlier)) {
            leave();
        }
    }
#endif

    struct Resume {
        ~Resume() { stats::game_resumed(); }
    } resume;

    stats::begin_frame(stats::FrameKind::Tick, static_cast<std::uint64_t>(g_frame));
#ifdef OPENRAC_FRONTEND
    // Opening the tick's measurements is independent of the previous job. The packet
    // interpreter and resource updates still need graphics ownership before committing it.
    if (g_window && !frontend::finish_render()) {
        leave();
    }
#endif
    g_vsync_since_kick = true;
    report_stall(sent || !sent_once);
    // With a window, the renderer draws the frame from the game's memory; without one, a frame is
    // only paced, at the game's frame rate.
#ifdef OPENRAC_FRONTEND
    // The tick's timing and picture go to the window.
    if (g_window) {
        // The tick about to be drawn was due at the time the last one set (frames between ticks
        // count from it).
        const auto period = tick_period();
        const auto now = std::chrono::steady_clock::now();

        // How late the tick is, for the window to leave a frame out rather than fall further behind
        // (not after a long stop, a level loading: the count below starts again from now).
        const bool counted = g_next_frame.time_since_epoch().count() != 0
                             && now <= g_next_frame + std::chrono::milliseconds(100);
        entered_late = std::chrono::duration<double>(entered - g_next_frame).count();
        set_late = std::chrono::duration<double>(now - g_next_frame).count();
        frontend::set_tick(
            g_next_frame.time_since_epoch().count() == 0 || now > g_next_frame + period
                ? now
                : g_next_frame,
            period,
            counted && now > g_next_frame ? std::chrono::duration<double>(now - g_next_frame)
                                          : std::chrono::duration<double>(0.0),
            counted && g_tick_resumed.time_since_epoch().count() != 0
                ? std::chrono::duration<double>(now - g_tick_resumed)
                : std::chrono::duration<double>(0.0)
        );
        const auto* ram = runtime::Memory::get().base();

        // The draws are counted again from the end of a picture, not from each send inside it.
        if (!within_picture) {
            g_draws = 0;
        }

        // Before the frame's measurements go to the render thread: the sound's health is a gauge of
        // this frame.
        watch_sound();

        // Inside a picture nothing is drawn; a blank with no send shows the last picture again.
        if (within_picture) {
            // The picture goes on: the window keeps what it shows until the blank that ends it.
        } else if (keep_unsent) {
            // The last picture is shown again; a closed window ends the program.
            if (!frontend::keep_picture()) {
                leave();
            }
        } else if (!keep
                   && !frontend::frame(
                       std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size()),
                       chain,
                       earlier,
                       draws
                   )) {
            leave();
        }
    }
#endif
    g_frame++;
    audio_tick();
    sample_state();
    crash_test();
    mods::frame();
    moby_states::tick();
    control::tick();
    // The level being played, once per change: the launcher reads this line for Discord's presence.
    static int shown_level = OPENRAC_OVERLAY_EXE;
    static int shown_bolts = -1;
    static long bolts_frame = 0;

    // A new level, or the return to the menus, shows its bolts again.
    if (const int level = openrac_game_loaded_overlay(); level != shown_level) {
        shown_level = level;
        shown_bolts = -1;

        // The menus between levels are not a level to name.
        if (level != OPENRAC_OVERLAY_EXE) {
            log::info("now playing level {}", level);
        }
    }

    // Its bolts too, when they change, at most every 600 frames: Discord takes few updates.
    if (shown_level != OPENRAC_OVERLAY_EXE && openrac_game_bolts != nullptr
        && (shown_bolts < 0 || g_frame >= bolts_frame + 600)) {
        // A count the game cannot read, or one that has not changed, is not said.
        if (const int bolts = openrac_game_bolts(); bolts >= 0 && bolts != shown_bolts) {
            shown_bolts = bolts;
            bolts_frame = g_frame;
            log::info("bolts {}", bolts);
        }
    }

    // The game's own per-frame work, when it has any.
    if (openrac_game_on_frame != nullptr) {
        openrac_game_on_frame(static_cast<unsigned>(g_frame));
    }

    run_tools();

    // Every 600 frames, so a run that crashes still leaves most of its files.
    if (g_frame % 600 == 0) {
        write_reach();
        write_state_dump();
    }

    // The run ends at --frames, or when the control client asks it to quit.
    if ((g_options.frames >= 0 && g_frame >= g_options.frames) || control::quitting()) {
#ifdef OPENRAC_FRONTEND
        // A fixed-length run can stop with its last owned snapshot still recording.
        if (g_window) {
            leave();
        }
#endif
        std::exit(0);  // finish() runs at exit
    }

    using namespace std::chrono;
    const auto now = steady_clock::now();

    // OPENRAC_FPS: the frames per second over each 300 frames, in the log. OPENRAC_UNCAPPED: no
    // wait for the next frame's time (the game then runs as fast as the machine allows: a measure,
    // not a way to play, since the game's tick is its frame).
    static const bool& fps =
        stats::probe("OPENRAC_FPS", "the ticks per second over each 300 ticks, in the log");
    static const bool uncapped =
        env::flag(env::Var::Uncapped) || moby_states::requested() || control::requested();
    static steady_clock::time_point fps_from = now;
    // OPENRAC_WATCH=ADDRESS:COUNT[:i|d|l|h],...: COUNT floats (or words, with i) from each ADDRESS,
    // each frame, in the log. d: words of an executable's global, at the loaded level's copy of it.
    // l: words of a level 0 global (D_L00_), at the loaded level's copy of it (OPENRAC_LDATA).
    // h: one hash of COUNT words (any count) from ADDRESS.
    static const std::optional<std::string> watch = env_string(env::Var::Watch);

    // Unset, nothing is watched.
    if (watch) {
        std::string line;

        // One comma-separated entry a pass, until the list ends.
        for (const char* at = watch->c_str(); at && *at;) {
            unsigned long address = 0, count = 1;
            char kind = 'f';

            std::sscanf(at, "%lx:%lu:%c", &address, &count, &kind);

            // A hash replaces the words: count is 0 after it, so none is logged.
            if (kind == 'h') {
                // h: a hash of COUNT words (no limit) from ADDRESS, to see where two runs'
                // memory first differs without logging it: 64-bit lanes, xor and multiply.
                // The start value and the multiplier are FNV-1a's 64-bit ones (documented).
                std::uint64_t hash = 0xcbf29ce484222325ull;
                const auto* lane = static_cast<const std::uint8_t*>(G(static_cast<gaddr>(address)));
                unsigned long n = count;

                // Two words, 8 bytes, a lane; the shift by 29 mixes the high bits down.
                for (; n >= 2; n -= 2, lane += 8) {
                    std::uint64_t v;

                    std::memcpy(&v, lane, 8);
                    hash = (hash ^ v) * 0x100000001b3ull;
                    hash ^= hash >> 29;
                }

                // An odd count leaves one 4-byte word.
                if (n != 0) {
                    std::uint32_t v;

                    std::memcpy(&v, lane, 4);
                    hash = (hash ^ v) * 0x100000001b3ull;
                }

                line += std::format(" {:016x}", hash);
                count = 0;
            }

            // At most 32 words an entry, 4 bytes each, to keep the line short.
            for (unsigned long i = 0; i < count && i < 32; ++i) {
                std::uint32_t w;
                const gaddr at_word = static_cast<gaddr>(address + 4 * i);

                // d and l read the loaded level's copy of a global; the rest read the address.
                const gaddr from = kind == 'd'   ? OPENRAC_DATA(at_word)
                                   : kind == 'l' ? OPENRAC_LDATA(0, at_word)
                                                 : at_word;
                std::memcpy(&w, G(from), 4);
                float f;

                std::memcpy(&f, &w, 4);
                // Floats unless the kind says words.
                line += kind != 'f' ? std::format(" {}", static_cast<std::int32_t>(w))
                                    : std::format(" {:.4f}", f);
            }

            line += " |";
            // The next entry follows a comma; with none, the list is done.
            at = std::strchr(at, ',');
            at = at ? at + 1 : nullptr;
        }

        log::info("frame {} watch{}", g_frame, line);
    }

    // OPENRAC_GUARD=FRAME:ADDRESS:BYTES[:SKIP]: from FRAME on, the first write (after SKIP) into
    // those bytes of game memory ends the program with the host's stack (runtime::guard_writes), to
    // find who corrupts it.
    static const std::optional<std::string> guard = env_string(env::Var::Guard);

    // Unset, no memory is guarded.
    if (guard) {
        unsigned long from = 0, address = 0, bytes = 4, skip = 0;  // one word unless BYTES says

        std::sscanf(guard->c_str(), "%lu:%lx:%lx:%lu", &from, &address, &bytes, &skip);

        // The guard is set from frame FROM on. g_frame counts up from 0, so the cast keeps its
        // value and the comparison is the one the implicit conversion made.
        if (static_cast<unsigned long>(g_frame) >= from) {
            runtime::guard_writes(
                static_cast<gaddr>(address),
                static_cast<std::uint32_t>(bytes),
                static_cast<std::uint32_t>(skip)
            );
        }
    }

    // OPENRAC_HITCH: each frame that took over 1.25 frame times, with how long, in the log.
    static const bool& hitch =
        stats::probe("OPENRAC_HITCH", "each tick that took over 1.25 tick times, in the log");
    static steady_clock::time_point hitch_from = now;

    // Only a run that asks for hitches measures them.
    if (hitch) {
        const double ms = duration<double, std::milli>(now - hitch_from).count();

        // Over 1.25 ticks, 1000 ms a second over the tick rate.
        if (ms > 1.25 * 1000.0 / tick_rate()) {
            log::info("frame {}: {:.1f} ms", g_frame, ms);
        }
    }

    hitch_from = now;

    // Once every 300 frames, when OPENRAC_FPS asks for it.
    if (fps && g_frame % 300 == 0) {
        const double seconds = duration<double>(now - fps_from).count();

        // No time passed means no rate to say.
        if (seconds > 0.0) {
            log::info("frame {}: {:.1f} frames per second", g_frame, 300.0 / seconds);
        }

        fps_from = now;
    }

    // An uncapped run goes to the next tick at once, with the frame's parity as the field.
    if (uncapped) {
        return static_cast<int>(g_frame & 1);
    }

    // On the first tick, or more than 100 ms behind, the clock starts again from now.
    if (g_next_frame.time_since_epoch().count() == 0 || now > g_next_frame + milliseconds(100)) {
        g_next_frame = now;
    }

    const auto period = tick_period();

    g_next_frame += period;
#ifdef OPENRAC_FRONTEND
    // Until the next tick is due, frames at the display's rate (each swap waits for a refresh),
    // the scene moved on from the last tick's to this one's by when each is shown.
    if (g_window) {
        int frames = 0;

        // Only a window that draws frames between ticks does; the time a screenshot took is added.
        if (frontend::wants_between()) {
            g_next_frame += frontend::take_shot_time();

            // Ends when no more frame fits before the tick is due.
            for (int drawn; (drawn = frontend::between(g_next_frame)) != 0; ++frames) {
                // A closed window ends the program.
                if (drawn < 0) {
                    leave();
                }

                g_next_frame += frontend::take_shot_time();
            }
        }

        frontend::note_between(frames, tick_work, entered_late, set_late);
    }
#endif
    {
        std::optional<stats::Scope> wait;
        bool render_pending = false;
#ifdef OPENRAC_FRONTEND
        render_pending = g_window && frontend::render_pending();
#endif
        // After a frame is queued, the window thread has no active recording until the next tick.
        if (!render_pending) {
            wait.emplace("wait", profiling::ZoneColour::Idle);
        }

        precise_wait::until(g_next_frame);
    }
#ifdef OPENRAC_FRONTEND
    openrac::platform::
        work_resumed();  // the next tick's work counts from here (performance_hint.h)

    // [debug tools] A paused game stays here, its last tick drawn again (frontend.h, hold).
    if (g_window && !frontend::hold()) {
        leave();
    }

    // With responsive_controls, the tick about to run reads the pad as it is now: read at the last
    // tick's end, it was the wait (and the frames drawn between ticks) old, up to a tick.
    if (g_window) {
        frontend::refresh_pads();
    }
#endif
    g_tick_resumed = steady_clock::now();
    crash::breadcrumb(
        crash::BreadcrumbThread::Main, "game tick resumed", g_frame, crash::BreadcrumbValue::Tick
    );

    return static_cast<int>(g_frame & 1);
}

}  // namespace openrac::program
