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

#include <array>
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
#include "openrac/game_copy.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/memory.h"
#include "openrac/sound_engine.h"
#include "program/control.h"
#include "program/moby_states.h"
#include "program/presence_line.h"
#include "program/program.h"
#include "program/undrawn_ticks.h"

#ifdef OPENRAC_FRONTEND
#include "debug_overlay.h"
#include "frontend.h"
#include "platform/performance_hint.h"
#include "polaris/features/scene/moby_pose.h"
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
        *reinterpret_cast<volatile std::uint32_t*>(openrac_guest_base + gaddr{0x0F000000u}) = 1;
    } else if (k == "host") {
        // Address 16 of the host is never mapped.
        // NOLINTNEXTLINE(performance-no-int-to-ptr): the test needs a host address that is never mapped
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
    if (path
        && !path->empty()
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): env.h's value ends in a NUL (env.h, value)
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

#ifdef OPENRAC_FRONTEND
    const std::int64_t since = g_window ? frontend::since_control() : -1;
#else
    const std::int64_t since = -1;
#endif
    // One comma-separated entry a pass, until the script ends.
    for (const char* at = script->c_str(); at && *at;) {
        unsigned long frame = 0;
        unsigned long address = 0;
        unsigned long value = 0;
        unsigned long length = 1;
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
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): kept between calls of end_game_tick, a free function of program.h, as g_next_frame is
std::chrono::steady_clock::time_point g_tick_resumed{};

// The game's tick length, stretched by a mod's slow motion (time_stretch) and the overlay's
// [debug tools] (debug_overlay.h).
std::chrono::nanoseconds tick_period() {
    auto period = field_rate().period();

    // The game's own slow motion, when it asks for one.
    if (openrac_game_tick_stretch > 1.0f) {
        period = std::chrono::nanoseconds(
            std::llround(static_cast<double>(period.count()) * openrac_game_tick_stretch)
        );
    }

    // A mod's slow motion (openrac_api.time_stretch): the same ticks, each lasting longer.
    if (const float stretch = mods::time_stretch(); stretch > 1.0f) {
        period =
            std::chrono::nanoseconds(std::llround(static_cast<double>(period.count()) * stretch));
    }
#ifdef OPENRAC_FRONTEND
    // The overlay's slow motion needs the window it lives in.
    if (g_window) {
        period = std::chrono::nanoseconds(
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
const std::chrono::steady_clock::time_point kStarted = std::chrono::steady_clock::now();
}  // namespace

int tick_rate() {
    // The game's own rate where its code has one built in (Going Commando's PAL counts in fiftieths:
    // its 1.2x steps and 1/50 s constants); otherwise 60, a PAL game being kept in its own 60 Hz mode.
    return openrac_game.tick_rate == 50 ? 50 : 60;
}

FieldRate field_rate() {
    return tick_rate() == 50 ? kPalFields : kNtscFields;
}

void finish() {
    write_reach();
    write_state_dump();
    openrac_guest_report_missing();
    // Frames a second since the program started, load times included: how fast a scripted run
    // (OPENRAC_UNCAPPED, OPENRAC_NO_RENDER) plays.
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - kStarted).count();
    log::info(
        "{} frames, {:.0f} a second",
        g_frame,
        seconds > 0.0 ? static_cast<double>(g_frame) / seconds : 0.0
    );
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

namespace {

// The game's own 50/60 Hz choice kept at 60 Hz, as options_menu::update does with a window. Without
// one, a PAL game stayed at 50 Hz: it read the 50 Hz copy of each level, which edited levels do not
// replace, and counted its time in fiftieths.
void keep_sixty_hz() {
    const openrac_front_end* fe = openrac_game_front_end;

    // Only a game with the choice has it set back, and only when it reads 50 Hz.
    if (fe != nullptr && fe->video_mode != 0 && openrac_guest_base[fe->video_mode] != 0) {
        openrac_guest_base[fe->video_mode] = 0;
    }
}

// What the blank knows of the display lists the game sent since the last one.
struct TickPicture {
    bool sent = false;         // A display list was sent since the last blank.
    bool sent_once = false;    // A display list was sent at some blank of the run.
    bool keep_unsent = false;  // None was sent after one had been: the last picture.
    std::uint32_t chain = 0;   // The display list the game sent last.
#ifdef OPENRAC_FRONTEND
    std::uint32_t draws = 0;  // The draws the game reported, or all bits when it reports none.
    bool keep = false;        // An undrawn tick keeps the last picture.
#endif
};

#ifdef OPENRAC_FRONTEND
// Captures a new picture from the game's memory for the window, unless `p` says the last one is
// kept; sets `p.keep`. A closed window ends the program.
void capture_picture(TickPicture& p) {
    // Only the window reads the game's memory for a picture.
    if (g_window) {
        const auto* ram = runtime::Memory::get().base();
        const std::span<const std::uint8_t> memory(ram, runtime::Memory::get().ram_size());

        // Imported moby classes live past RAM (rac1/host/foreign_class.c): poses read them there.
        scene::set_moby_class_region({ram + GUEST_PORT_LOW, GUEST_PORT_LOW_SIZE}, GUEST_PORT_LOW);
        // Undrawn ticks preserve the last picture.
        static UndrawnTicks undrawn;
        const bool in_level = openrac_game_loaded_overlay() != OPENRAC_OVERLAY_EXE;

        p.keep = undrawn.keep(g_reports_draws, p.draws, in_level);
        const bool capture = !p.keep_unsent && !p.keep;

        // A new picture is captured now; a closed window ends the program.
        if (capture && !frontend::prepare_frame(memory, p.chain)) {
            leave();
        }
    }
}
#endif

// Takes what the game sent since the last blank, and with a window captures its picture.
TickPicture take_picture() {
    // A blank with no display list sent since the last one: the game drew nothing new into the
    // chip, and the console's screen shows the picture it showed. Waiting on a load the game sends
    // nothing (rac1: DoSpaceTransition's waits after the flight, the whole load once Start skipped
    // it), and the list buffers the window would read again are the old program's, which the load
    // writes over: drawn, they came out as flat red planes and lines over the stars. Before the
    // game's first list there is no picture to keep.
    static bool sent_once = false;
    TickPicture p;

    p.sent = !g_vsync_since_kick;
    p.keep_unsent = !p.sent && sent_once;
    sent_once = sent_once || p.sent;
    p.sent_once = sent_once;
    p.chain = g_chain;
    // This blank ends a picture the game said spans its sends (program/picture_lists.h).
    g_picture_lists.end();
#ifdef OPENRAC_FRONTEND
    p.draws = g_reports_draws ? g_draws : ~0u;
    capture_picture(p);
#endif

    return p;
}

#ifdef OPENRAC_FRONTEND
// How late the tick came, after its due time, in seconds (OPENRAC_MOTION_LOG).
struct Lateness {
    double entered = 0.0;  // When end_game_tick began.
    double set = 0.0;      // When the window was given the tick's timing.
};

// Gives the window the tick's timing, and notes in `late` how late the tick is. `entered` is when
// end_game_tick began.
void set_tick_timing(std::chrono::steady_clock::time_point entered, Lateness& late) {
    // The tick about to be drawn was due at the time the last one set (frames between ticks
    // count from it).
    const auto period = tick_period();
    const auto now = std::chrono::steady_clock::now();

    // How late the tick is, for the window to leave a frame out rather than fall further behind
    // (not after a long stop, a level loading: the count below starts again from now).
    const bool counted = g_next_frame.time_since_epoch().count() != 0
                         && now <= g_next_frame + std::chrono::milliseconds(100);
    late.entered = std::chrono::duration<double>(entered - g_next_frame).count();
    late.set = std::chrono::duration<double>(now - g_next_frame).count();
    frontend::set_tick(
        g_next_frame.time_since_epoch().count() == 0 || now > g_next_frame + period ? now
                                                                                    : g_next_frame,
        period,
        counted && now > g_next_frame ? std::chrono::duration<double>(now - g_next_frame)
                                      : std::chrono::duration<double>(0.0),
        counted && g_tick_resumed.time_since_epoch().count() != 0
            ? std::chrono::duration<double>(now - g_tick_resumed)
            : std::chrono::duration<double>(0.0)
    );
}

// The tick's timing and picture go to the window: drawn, the last one shown again, or nothing
// inside a picture. A closed window ends the program.
void draw_tick(
    const TickPicture& p, std::chrono::steady_clock::time_point entered, Lateness& late
) {
    // Without a window there is nothing to draw.
    if (!g_window) {
        return;
    }

    set_tick_timing(entered, late);
    const auto* ram = runtime::Memory::get().base();

    // The draws are counted again from the end of a picture.
    g_draws = 0;

    // Before the frame's measurements go to the render thread: the sound's health is a gauge of
    // this frame.
    watch_sound();

    // A blank with no send shows the last picture again.
    if (p.keep_unsent) {
        // The last picture is shown again; a closed window ends the program.
        if (!frontend::keep_picture()) {
            leave();
        }
    } else if (!p.keep
               && !frontend::frame(
                   std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size()),
                   p.chain,
                   p.draws
               )) {
        leave();
    }

    // The picture's earlier lists go with it, drawn or not.
    frontend::forget_sent_lists();
}
#endif

// The level being played, once per change: the launcher reads this line for Discord's presence.
// Its bolts too, when they change, at most every 600 frames.
void say_level_and_bolts() {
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
}

// What the player does beyond a level (openrac_game_presence), once per change that lasts: the
// launcher reads this line for Discord's presence too.
void say_presence() {
    // Long enough for any game's line, whose words are short.
    static constexpr int kLineBytes = 160;
    static PresenceLine shown;

    // Only a game with something to say installs it.
    if (openrac_game_presence == nullptr) {
        return;
    }

    std::array<char, kLineBytes> line{};

    // The game cannot tell now, so the last line stands.
    if (openrac_game_presence(line.data(), static_cast<int>(line.size())) == 0) {
        return;
    }

    // A line that lasted is said once; an empty one ends what was said before it.
    if (const std::optional<std::string> said = shown.next(line.data())) {
        log::info("presence {}", said->empty() ? "none" : *said);
    }
}

// The frame's own work, after the picture: the count, the sound, the crash state, the mods, the
// scripted runs, the level line, the game's and the tools' work, and the files written each 600.
void frame_work() {
    g_frame++;
    openrac_sound_ticked();
    audio_tick();
    sample_state();
    crash_test();
    mods::frame();
    moby_states::tick();
    control::tick();
    say_level_and_bolts();
    say_presence();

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
}

// Ends the program at --frames, or when the control client asks it to quit; returns otherwise.
void end_when_done() {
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
}

// The run's debugging switches for each tick, read once, at the first tick that gets this far.
struct TickSwitches {
    // OPENRAC_FPS: the frames per second over each 300 frames, in the log.
    const bool& fps;
    // OPENRAC_UNCAPPED: no wait for the next frame's time (the game then runs as fast as the
    // machine allows: a measure, not a way to play, since the game's tick is its frame).
    bool uncapped;
    // OPENRAC_WATCH=ADDRESS:COUNT[:i|d|l|h],...: COUNT floats (or words, with i) from each ADDRESS,
    // each frame, in the log. d: words of an executable's global, at the loaded level's copy of it.
    // l: words of a level 0 global (D_L00_), at the loaded level's copy of it (OPENRAC_LDATA).
    // h: one hash of COUNT words (any count) from ADDRESS.
    std::optional<std::string> watch;
    // OPENRAC_GUARD=FRAME:ADDRESS:BYTES[:SKIP]: from FRAME on, the first write (after SKIP) into
    // those bytes of game memory ends the program with the host's stack (runtime::guard_writes), to
    // find who corrupts it.
    std::optional<std::string> guard;
    // OPENRAC_HITCH: each frame that took over 1.25 frame times, with how long, in the log.
    const bool& hitch;
};

// Returns the switches, read at the first call in the order of their members.
const TickSwitches& tick_switches() {
    static const TickSwitches switches{
        stats::probe("OPENRAC_FPS", "the ticks per second over each 300 ticks, in the log"),
        env::flag(env::Var::Uncapped) || moby_states::requested() || control::requested(),
        env_string(env::Var::Watch),
        env_string(env::Var::Guard),
        stats::probe("OPENRAC_HITCH", "each tick that took over 1.25 tick times, in the log"),
    };

    return switches;
}

// h: a hash of COUNT words (no limit) from ADDRESS, to see where two runs'
// memory first differs without logging it: 64-bit lanes, xor and multiply.
// The start value and the multiplier are FNV-1a's 64-bit ones (documented).
std::uint64_t hash_words(unsigned long address, unsigned long count) {
    std::uint64_t hash = 0xcbf29ce484222325ull;
    const std::uint8_t* lane = openrac_guest_base + static_cast<gaddr>(address);
    unsigned long n = count;

    // Two words, 8 bytes, a lane; the shift by 29 mixes the high bits down.
    for (; n >= 2; n -= 2, lane += 8) {
        std::uint64_t v = 0;

        std::memcpy(&v, lane, 8);
        hash = (hash ^ v) * 0x100000001b3ull;
        hash ^= hash >> 29;
    }

    // An odd count leaves one 4-byte word.
    if (n != 0) {
        std::uint32_t v = 0;

        std::memcpy(&v, lane, 4);
        hash = (hash ^ v) * 0x100000001b3ull;
    }

    return hash;
}

// The address a watched word is read at: d and l read the loaded level's copy of a global; the
// rest read the address.
gaddr watched_address(char kind, gaddr at_word) {
    // d: an executable's global, at the loaded level's copy of it.
    if (kind == 'd') {
        return OPENRAC_DATA(at_word);
    }

    // l: a level 0 global, at the loaded level's copy of it.
    if (kind == 'l') {
        return OPENRAC_LDATA(0, at_word);
    }

    return at_word;
}

// Adds one OPENRAC_WATCH entry (the text at `at`, up to its comma) to the log line `line`.
void watch_entry(const char* at, std::string& line) {
    unsigned long address = 0;
    unsigned long count = 1;
    char kind = 'f';

    std::sscanf(at, "%lx:%lu:%c", &address, &count, &kind);

    // A hash replaces the words: count is 0 after it, so none is logged.
    if (kind == 'h') {
        line += std::format(" {:016x}", hash_words(address, count));
        count = 0;
    }

    // At most 32 words an entry, 4 bytes each, to keep the line short.
    for (unsigned long i = 0; i < count && i < 32; ++i) {
        std::uint32_t w = 0;
        const gaddr at_word = static_cast<gaddr>(address + 4 * i);
        const gaddr from = watched_address(kind, at_word);

        std::memcpy(&w, G(from), 4);
        float f = 0.0f;

        std::memcpy(&f, &w, 4);
        // Floats unless the kind says words.
        line += kind != 'f' ? std::format(" {}", static_cast<std::int32_t>(w))
                            : std::format(" {:.4f}", f);
    }

    line += " |";
}

// Logs the words OPENRAC_WATCH (`watch`) names, one line a frame.
void log_watches(const std::optional<std::string>& watch) {
    // Unset, nothing is watched.
    if (!watch) {
        return;
    }

    std::string line;

    // One comma-separated entry a pass, until the list ends.
    for (const char* at = watch->c_str(); at && *at;) {
        watch_entry(at, line);
        // The next entry follows a comma; with none, the list is done.
        at = std::strchr(at, ',');
        at = at ? at + 1 : nullptr;
    }

    log::info("frame {} watch{}", g_frame, line);
}

// Guards the game memory OPENRAC_GUARD (`guard`) names, from its frame on.
void apply_guard(const std::optional<std::string>& guard) {
    // Unset, no memory is guarded.
    if (!guard) {
        return;
    }

    unsigned long from = 0;
    unsigned long address = 0;
    unsigned long bytes = 4;  // one word unless BYTES says
    unsigned long skip = 0;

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

// Logs a frame that took over 1.25 frame times, when `hitch` asks; `now` is this frame's time.
void log_hitch(bool hitch, std::chrono::steady_clock::time_point now) {
    static std::chrono::steady_clock::time_point hitch_from = now;

    // Only a run that asks for hitches measures them.
    if (hitch) {
        const double ms = std::chrono::duration<double, std::milli>(now - hitch_from).count();

        // Over 1.25 ticks, 1000 ms a second over the tick rate.
        if (ms > 1.25 * 1000.0 / field_rate().hz()) {
            log::info("frame {}: {:.1f} ms", g_frame, ms);
        }
    }

    hitch_from = now;
}

// Logs the frames per second once every 300 frames, when `fps` asks; `now` is this frame's time.
void log_fps(bool fps, std::chrono::steady_clock::time_point now) {
    static std::chrono::steady_clock::time_point fps_from = now;

    // Once every 300 frames, when OPENRAC_FPS asks for it.
    if (fps && g_frame % 300 == 0) {
        const double seconds = std::chrono::duration<double>(now - fps_from).count();

        // No time passed means no rate to say.
        if (seconds > 0.0) {
            log::info("frame {}: {:.1f} frames per second", g_frame, 300.0 / seconds);
        }

        fps_from = now;
    }
}

// Sets when the next tick is due, one tick period after this one's; `now` is this frame's time.
void set_next_tick(std::chrono::steady_clock::time_point now) {
    using std::chrono::nanoseconds;
    // The sound stood silent this long while the game stood (a load, a hitch, the port's menu):
    // the ticks drop the same time, so the picture and the sound stay in step.
    const nanoseconds held(openrac_sound_take_held_ns());
    // The rest of a lateness up to what the sound plays on is caught up; past it the game runs
    // slower than real time, and the clock starts again from now.
    const nanoseconds catch_up(openrac_sound_stall_ns());

    // On the first tick the clock starts from now.
    if (g_next_frame.time_since_epoch().count() == 0) {
        g_next_frame = now;
    } else {
        g_next_frame += std::chrono::duration_cast<std::chrono::steady_clock::duration>(held);

        // Still further behind than the catch-up.
        if (now > g_next_frame + catch_up) {
            g_next_frame = now;
        }
    }

    g_next_frame += std::chrono::duration_cast<std::chrono::steady_clock::duration>(tick_period());
}

#ifdef OPENRAC_FRONTEND
// Until the next tick is due, frames at the display's rate (each swap waits for a refresh),
// the scene moved on from the last tick's to this one's by when each is shown.
void draw_between(double tick_work, const Lateness& late) {
    // Without a window there are no frames between ticks.
    if (!g_window) {
        return;
    }

    int frames = 0;

    // Only a window that draws frames between ticks does; the time a screenshot took is added.
    if (frontend::wants_between()) {
        g_next_frame += frontend::take_shot_time();

        // Ends when no more frame fits before the tick is due.
        for (int drawn = 0; (drawn = frontend::between(g_next_frame)) != 0; ++frames) {
            // A closed window ends the program.
            if (drawn < 0) {
                leave();
            }

            g_next_frame += frontend::take_shot_time();
        }
    }

    frontend::note_between(frames, tick_work, late.entered, late.set);
}
#endif

// Waits until the next tick is due, measured as a wait unless a frame is still being rendered.
void wait_for_next_tick() {
    std::optional<stats::Scope> wait;
#ifdef OPENRAC_FRONTEND
    const bool render_pending = g_window && frontend::render_pending();
#else
    const bool render_pending = false;
#endif

    // After a frame is queued, the window thread has no active recording until the next tick.
    if (!render_pending) {
        wait.emplace("wait", profiling::ZoneColour::Idle);
    }

    // Exact pictures are only for somebody who looks at them.
    if (openrac_game_naps != 0) {
        precise_wait::nap_until(g_next_frame);
    } else {
        precise_wait::until(g_next_frame);
    }
}

#ifdef OPENRAC_FRONTEND
// After the wait: the next tick's work counts from here, a paused game holds here, and the pads
// are read again.
void after_wait() {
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
}
#endif

// The game's code stops at the blank: the breadcrumb and the measurements say so, then the
// writes and the 60 Hz choice go into its memory.
void yield_tick() {
    crash::breadcrumb(
        crash::BreadcrumbThread::Main, "game tick yielded", g_frame, crash::BreadcrumbValue::Tick
    );
    // [debug tools] The game's own code stops here and goes on when this returns: its time is the
    // tick's (common/stats.h). The tick's frame of measurements begins.
    stats::game_yielded();
    // Render snapshots own their values, so next-tick writes precede the overlapping CPU capture.
    apply_writes();
    keep_sixty_hz();
}

// Does this frame's work of the debugging switches; `now` is this frame's time. Returns whether
// the run is uncapped.
bool run_debug_switches(std::chrono::steady_clock::time_point now) {
    const TickSwitches& switches = tick_switches();

    log_watches(switches.watch);
    apply_guard(switches.guard);
    log_hitch(switches.hitch, now);
    log_fps(switches.fps, now);

    return switches.uncapped || openrac_game_runs_ahead != 0;
}

// Tells the stats the game's code goes on when end_game_tick returns, however it returns.
struct Resume {
    Resume() = default;
    Resume(const Resume&) = delete;
    Resume(Resume&&) = delete;
    Resume& operator=(const Resume&) = delete;
    Resume& operator=(Resume&&) = delete;

    ~Resume() { stats::game_resumed(); }
};

}  // namespace

int end_game_tick() {
#ifdef OPENRAC_FRONTEND
    // The game's work for this tick, for OPENRAC_MOTION_LOG: from the end of the last wait to here.
    const double tick_work =
        g_tick_resumed.time_since_epoch().count() == 0
            ? 0.0
            : std::chrono::duration<double>(std::chrono::steady_clock::now() - g_tick_resumed)
                  .count();
    const auto entered = std::chrono::steady_clock::now();
    Lateness late;  // after the tick's due time (OPENRAC_MOTION_LOG)
#endif

    yield_tick();
    const TickPicture picture = take_picture();
    const Resume resume{};

    stats::begin_frame(stats::FrameKind::Tick, static_cast<std::uint64_t>(g_frame));
#ifdef OPENRAC_FRONTEND
    // Opening the tick's measurements is independent of the previous job. The packet
    // interpreter and resource updates still need graphics ownership before committing it.
    if (g_window && !frontend::finish_render()) {
        leave();
    }
#endif
    g_vsync_since_kick = true;
    report_stall(picture.sent || !picture.sent_once);
    // With a window, the renderer draws the frame from the game's memory; without one, a frame is
    // only paced, at the game's frame rate.
#ifdef OPENRAC_FRONTEND
    draw_tick(picture, entered, late);
#endif
    frame_work();
    end_when_done();
    const auto now = std::chrono::steady_clock::now();

    // An uncapped run goes to the next tick at once, with the frame's parity as the field.
    if (run_debug_switches(now)) {
        return static_cast<int>(g_frame & 1);
    }

    set_next_tick(now);
#ifdef OPENRAC_FRONTEND
    draw_between(tick_work, late);
#endif
    wait_for_next_tick();
#ifdef OPENRAC_FRONTEND
    after_wait();
#endif
    g_tick_resumed = std::chrono::steady_clock::now();
    crash::breadcrumb(
        crash::BreadcrumbThread::Main, "game tick resumed", g_frame, crash::BreadcrumbValue::Tick
    );

    return static_cast<int>(g_frame & 1);
}

}  // namespace openrac::program
