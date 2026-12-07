// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The port's log: one line per message, to stderr and, once a session is open, to the session's
// file too. Messages are formatted with std::format.
//
// A session is one run of a game: its log is `<folder>/<name>.log`, begun afresh each run, with
// the runs before it moved along to `<name>.1.log` (the last one) ... `<name>.<keep>.log` (the
// oldest kept), so a log a player sends is one run and small. It starts with a header (the
// versions, the system, the command line) that a crash report (common/crash.h) repeats. The last
// lines are also kept in memory, for the same report. In the file and in memory the player's home
// folder reads `~`.

#pragma once

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace openrac::log {

// How much a message matters, least first. A message below the level set_level sets is dropped.
enum class Level {
    // Everything: each frame's DMA chains, texture uploads (OPENRAC_LOG=debug).
    Debug,
    // More about what the game does: level loads, pad changes, callers (OPENRAC_LOG=verbose).
    Verbose,
    // A notable event: a level loaded, a mod loaded, the renderer chosen.
    Info,
    // Something wrong that the port works around.
    Warn,
    // A failure the player or developer needs to see: a file that cannot be read.
    Error
};

// Sets the level below which messages are dropped. Info by default; OPENRAC_LOG=verbose or debug in
// the environment lowers it. The level is not guarded by the log's lock.
void set_level(Level level);
// Returns the level set_level set, or the one OPENRAC_LOG names before any call.
Level level();

// Returns whether Verbose messages are written, for callers that do work only to build one.
inline bool verbose_on() {
    return level() <= Level::Verbose;
}

// Writes every later message to the file at `path` as well, appended to it. A null or empty path
// stops it. It takes the place of the session's file, and the file's size limit counts afresh.
void set_file(const char* path);

// Moves the earlier sessions' logs along (`<name>.log` to `<name>.1.log`, ..., the one past
// `<name>.<keep>.log` removed) and opens `<dir>/<name>.log` new for this one. False when it cannot
// be written (the messages still go to stderr).
bool open_session(const std::filesystem::path& dir, const std::string& name, int keep = 5);

// Makes the renames open_session makes, on their own (for tests). A `keep` of 0 or less removes
// `<name>.log` and moves nothing.
void rotate(const std::filesystem::path& dir, const std::string& name, int keep);

// Returns the file of session `n` (0: this one): `<dir>/<name>.log`, `<dir>/<name>.<n>.log`.
std::filesystem::path session_file(
    const std::filesystem::path& dir, const std::string& name, int n
);

// Adds a line to the session's header: written to the log as it is (unless `to_file` is false: a
// fact learnt later and logged in its own words, the graphics card), and kept for crash reports.
void header(std::string_view line, bool to_file = true);
// Returns the header so far, a line each ('\n').
std::string header_text();

// After this many bytes in a session's file, only warnings and errors are written to it (the rest
// goes on to stderr): a debugging switch left on cannot fill the disc.
inline constexpr std::size_t kSessionFileLimit = std::size_t{32} * 1024 * 1024;

// Returns `text` with the player's home folder ($HOME, %USERPROFILE%) as `~`.
std::string tidy(std::string_view text);
// Returns the home folder tidy() replaces (empty: none known), found at the first call.
const std::string& home();

// A line that would come every frame, said only the first `times` times in a run:
//     static log::Capped told(100);
//     if (told()) log::info(...);
//
// Not thread-safe: a static one is shared by every thread that reaches it.
class Capped {
public:
    // Allows `times` lines; 0 or less allows none.
    explicit constexpr Capped(int times) : m_left(times) {}

    // Returns true while lines are left, counting this one as said.
    bool operator()() {
        // Once the lines are used up, every later call says no.
        if (m_left <= 0) {
            return false;
        }

        --m_left;

        return true;
    }

private:
    int m_left;  // The lines still allowed.
};

// Writes `message` as a line of `level` to stderr (and Android's log), to the recent lines and to
// the open file. Takes the log's lock. It does not check the level; the functions below do.
void write(Level level, std::string_view message);

// Formats and writes a Debug message, unless the level drops it.
template <typename... Args>
void debug(std::format_string<Args...> fmt, Args&&... args) {
    // A dropped message is not formatted.
    if (level() <= Level::Debug) {
        write(Level::Debug, std::format(fmt, std::forward<Args>(args)...));
    }
}

// Formats and writes a Verbose message, unless the level drops it.
template <typename... Args>
void verbose(std::format_string<Args...> fmt, Args&&... args) {
    // A dropped message is not formatted.
    if (level() <= Level::Verbose) {
        write(Level::Verbose, std::format(fmt, std::forward<Args>(args)...));
    }
}

// Formats and writes a Info message, unless the level drops it.
template <typename... Args>
void info(std::format_string<Args...> fmt, Args&&... args) {
    // A dropped message is not formatted.
    if (level() <= Level::Info) {
        write(Level::Info, std::format(fmt, std::forward<Args>(args)...));
    }
}

// Formats and writes a Warn message, unless the level drops it.
template <typename... Args>
void warn(std::format_string<Args...> fmt, Args&&... args) {
    // A dropped message is not formatted.
    if (level() <= Level::Warn) {
        write(Level::Warn, std::format(fmt, std::forward<Args>(args)...));
    }
}

// Formats and writes an Error message, which no level drops.
template <typename... Args>
void error(std::format_string<Args...> fmt, Args&&... args) {
    write(Level::Error, std::format(fmt, std::forward<Args>(args)...));
}

// Logs the message as an error, writes a crash report (common/crash.h) once the session has a
// folder for them, and ends the program.
[[noreturn]] void fatal(std::string_view message);

// Formats the message and hands it to fatal.
template <typename... Args>
[[noreturn]] void fatalf(std::format_string<Args...> fmt, Args&&... args) {
    fatal(std::format(fmt, std::forward<Args>(args)...));
}

// ---- For the crash report: no allocation, no lock (common/crash.cpp) ----

// Returns the session file's descriptor, or -1 when no file is open.
int file_descriptor();
// Returns the header as it was last written (a buffer that lives as long as the program), cut at
// 8 KB.
std::string_view header_for_crash();
// Calls emit(text, length, context) for each of the last lines, the oldest first.
void recent_lines(void (*emit)(const char* text, std::size_t length, void* context), void* context);

}  // namespace openrac::log
