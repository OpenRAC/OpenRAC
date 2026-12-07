// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Crash reports: when the program stops on a fault (runtime/crash.cpp's signal and exception
// handlers), a fatal error (log::fatal) or a trap the game raises on purpose, a text file
// `<data>/crashes/crash-<date>_<time>.txt` says why, with the native backtrace, what the game was
// doing (the level, its game mode, the frame, where the hero and the camera were, the moby whose
// update was running), recent main/render activity (common/breadcrumbs.h), the log's last lines
// and the session's header (common/log.h). The reason, the backtrace, activity and state also go
// to the session log and to stderr, so the log alone is enough.
//
// report() can run inside a signal handler: it writes with write() from buffers allocated before
// (configure()). Its own formatting never allocates or takes a lock; Windows symbol lookup
// uses DbgHelp and remains best-effort rather than async-signal-safe.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace openrac::crash {

// Why the program stopped, as the report's first lines name it (kind_name()).
enum class Kind {
    Signal,     // a fault: an access to memory that is not there, an illegal instruction...
    Exception,  // the same on Windows (a structured exception), or a C++ exception nobody caught
    Fatal,      // the port gave up (log::fatal)
    Trap,       // the game's own code raised a trap: a failed assertion of its own
};

// What the game was doing, sampled each frame (cheap: plain stores).
struct GameState {
    long frame = -1;         // the frame counter when sampled, or -1 before the first frame
    int level = -1;          // the level loaded, or -1 (the boot program: title and menus)
    bool has_mode = false;   // true when `mode` was read
    std::uint32_t mode = 0;  // the game's mode word (rac1: 0x15F6A8)
    bool has_hero = false;   // true when `hero` was read
    float hero[3] = {0.0f, 0.0f, 0.0f};    // the hero's position: x, y, z
    bool has_camera = false;               // true when `camera` was read
    float camera[3] = {0.0f, 0.0f, 0.0f};  // the camera's position: x, y, z
};

// The moby (the game's object) whose update was running when the program stopped. Not sampled each
// frame: the game asks for it while the report is written (set_moby_source), from the signal
// handler too, so what it reads must be plain reads of memory known to be there.
struct Moby {
    std::uint32_t address = 0;               // in game memory
    int oclass = -1;                         // its class (rac1: +0xA6)
    float position[3] = {0.0f, 0.0f, 0.0f};  // x, y, z
    bool has_uid = false;                    // true when `uid` is set
    int uid = 0;                             // its id in the level's placements, when it has one
};

// The game's answer to "which moby was being updated": true and `out` filled, or false (none, or
// the game does not say). Called by report() and write_report(); null: never asked.
using MobySource = bool (*)(Moby& out);
// Sets the function report() asks for the moby; null stops asking. Any thread may call it.
void set_moby_source(MobySource source);

// Sets where reports go (`folder` is made when the first is written), the program's name and the
// session's id (the time it started, as the log's header has it). Prepares what report() needs:
// it allocates and loads Windows symbols, so it runs at startup, before any handler can fire.
void configure(
    const std::filesystem::path& folder, const std::string& program, const std::string& session
);

// Gives this thread's signal handler an alternate stack, so a stack that overflowed can still be
// reported (POSIX; nothing on Windows). Each thread that runs game code calls it once. The stack is
// never freed.
void prepare_thread();

// The native mods loaded (port/game/common/mods.h, docs/port/MODS.md): every report lists them,
// and says which one holds a frame of the backtrace (its library's load address is `base`). The
// array is the caller's and must last as long as the program; set once, after loading.
struct ModImage {
    const char* id;       // the mod's id
    const char* version;  // the mod's version text
    const char* file;     // the library's file name
    const void* base;     // where the system loaded it
};

// Sets the `count` mods every report lists; null `mods` lists none. Called once, at startup.
void set_mods(const ModImage* mods, int count);
// Sets where to read the script mod running when the report is written
// (game/common/mod_scripts.cpp): *current is its id, or null when no script runs. The pointer must
// last as long as the program.
void set_running_script(const char* const* current);

// Stores what the game is doing this frame, for the next report. Called by the game thread each
// frame; plain stores, no lock, so a report may see a frame half written.
void set_state(const GameState& state);
// Returns the last state set_state() stored.
const GameState& state();

// Retains a bounded Vulkan diagnostic independently of the session log level. The ring keeps the
// last 64; a longer message is cut. Allocates nothing and does not wait.
void note_vulkan(std::string_view message) noexcept;

// Writes the report, once (a second call while one is being written, or after, does nothing and
// returns null). Returns the path of the file written, or null when none could be (no folder yet).
// Runs inside a signal handler: it allocates nothing and takes no lock of its own.
const char* report(const char* reason, Kind kind = Kind::Signal);

// ---- Pieces, for the handlers and the tests ----

// Writes the report's file name, "crash-2026-10-17_14-03-22.txt", for that local time
// (utc + offset seconds) into `out`, cut to `size` bytes with its NUL.
void file_name(long long utc_seconds, long offset_seconds, char* out, std::size_t size);
// Writes the local time as "2026-10-17 14:03:22 +0200" into `out`, cut to `size` bytes with its
// NUL.
void format_time(long long utc_seconds, long offset_seconds, char* out, std::size_t size);
// Returns the local time's offset from UTC now, in seconds. Reads the time zone, so it runs in
// configure(), not in a handler.
long local_offset();

// Writes the whole report to `fd`, as report() writes it to the file (for the tests: no file is
// made). `utc_seconds` is the time the report gives.
void write_report(int fd, const char* reason, Kind kind, long long utc_seconds);

// Text built in a fixed buffer without allocating (a reason in a signal handler).
//
// Copyable. Text past the buffer is cut; the buffer always ends in a NUL. Each call returns the
// object, so calls chain.
class Text {
public:
    // Appends `s`; a null `s` appends nothing.
    Text& str(const char* s);
    // Appends `v` in decimal, with a '-' when negative.
    Text& dec(long long v);
    // Appends `v` in hexadecimal as "0x" and capital digits, padded with zeros to `digits` digits
    // (at most 16).
    Text& hex(std::uint64_t v, int digits = 0);

    // Returns the text, NUL-terminated; it lives as long as the object.
    [[nodiscard]] const char* c_str() const { return m_buf; }

    // Returns the text's length in bytes, without the NUL.
    [[nodiscard]] std::size_t size() const { return m_len; }

private:
    char m_buf[512] = {};   // The text and its NUL; a size that holds a reason line with room.
    std::size_t m_len = 0;  // Bytes used, without the NUL.
};

// Returns the name the report uses for `kind`: "fault", "exception", "fatal error" or "game trap".
const char* kind_name(Kind kind);

}  // namespace openrac::crash
