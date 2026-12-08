// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The log's writer (log.h): the level, the session's file and its rotation, the recent lines, the
// header and the home folder that tidy() hides. One lock guards the file and what is kept.

#include "log.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "common/crash.h"
#include "common/env.h"
#include "common/line_ring.h"

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace openrac::log {
namespace {

namespace fs = std::filesystem;

// Returns the level OPENRAC_LOG names: debug or verbose, and Info for any other value or none.
Level initial_level() {
    const std::optional<std::string_view> named = env::value(env::Var::Log);

    // Each of the two levels below Info is named by its whole word, nothing else.
    if (named == "debug") {
        return Level::Debug;
    }

    // Verbose, the level between Debug and Info.
    if (named == "verbose") {
        return Level::Verbose;
    }

    return Level::Info;
}

// Returns the level the log keeps, read from OPENRAC_LOG at the first call. Read there rather than
// at static initialisation, so that env's one reading of the environment is not taken before main.
Level& current_level() {
    static Level level = initial_level();

    return level;
}

// Returns the player's home folder from the environment without its trailing slashes; empty when
// it is unset or is the root.
std::string find_home() {
#if defined(_WIN32)
    std::string h = env::system_variable("USERPROFILE").value_or("");
#else
    std::string h = env::system_variable("HOME").value_or("");
#endif
    // The folder has to end where its name does, for tidy() to check the character after it.
    while (h.size() > 1 && (h.back() == '/' || h.back() == '\\')) {
        h.pop_back();
    }

    // A home of "/" (a service account) would turn every path into ~: none then.
    return h.size() > 1 ? h : std::string();
}

// The log's state. `lock` guards every part, and every writer takes it. The crash handler reads
// `fd`, `recent`, `header_copy` and `header_length` without it (log.h), so those are fixed-size
// storage that needs no allocation. Nothing here has a destructor that closes the file: the log
// keeps working while other statics are destroyed at exit.
struct LogState {
    std::mutex lock;            // Guards every member below.
    std::FILE* file = nullptr;  // The session's file or set_file's; null when none is open.
    int fd = -1;                // file's descriptor, for the crash report; -1 when none is open.
    std::size_t written = 0;    // Bytes written to file since it was opened.
    bool limit_told = false;    // True once file has said it reached kSessionFileLimit.

    // The last lines for a crash report: 200 of up to 300 bytes (60 KB), kept from the start.
    LineRing<200, 300> recent;

    // The header, kept in a buffer of its own so the crash handler reads it without allocating.
    std::string header;             // Every header line so far.
    char header_copy[8192]{};       // The start of header, 8 KB; a longer header is cut here.
    std::size_t header_length = 0;  // The bytes of header_copy in use.
};

// The log's one state, behind the free functions of log.h; the crash handler reads part of it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): log.h API; crash handler
constinit LogState g_log;

// Returns the word in brackets that starts a line of `level`.
const char* prefix(Level level) {
    // Each level has its own word.
    switch (level) {
        case Level::Debug:  // OPENRAC_LOG=debug
            return "debug";
        case Level::Verbose:  // OPENRAC_LOG=verbose
            return "verbose";
        case Level::Info:  // the default level
            return "info";
        case Level::Warn:  // written out in full
            return "warning";
        case Level::Error:  // never dropped
            return "error";
    }

    // Only a value outside the enum, made by a cast, gets here.
    return "?";
}

// Closes the open file, if any. The caller holds g_log.lock.
void close_file() {
    // Before a session starts, or after set_file stops one, no file is open.
    if (g_log.file != nullptr) {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): raw FILE*, never closed at exit
        std::fclose(g_log.file);
        g_log.file = nullptr;
        g_log.fd = -1;
    }
}

// Closes the open file and opens `path` with std::fopen's `mode`, its size counted from 0. A null
// or empty `path`, or a failed open, leaves no file open. The caller holds g_log.lock.
void open_file(const char* path, const char* mode) {
    close_file();
    g_log.written = 0;
    g_log.limit_told = false;

    // An empty path is how set_file is told to stop writing to a file.
    if (path != nullptr && path[0] != '\0') {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): raw FILE*, never closed at exit
        g_log.file = std::fopen(path, mode);
        // A failed open leaves no descriptor for the crash report.
        g_log.fd = g_log.file != nullptr ? fileno(g_log.file) : -1;
    }
}

// Writes `line` and a newline to the open file and flushes it at once, counting the bytes; does
// nothing when no file is open. The caller holds g_log.lock. It does not check the size limit.
void to_file(std::string_view line) {
    // Before a session starts, or after set_file stops one, no file is open.
    if (g_log.file == nullptr) {
        return;
    }

    std::fwrite(line.data(), 1, line.size(), g_log.file);
    std::fputc('\n', g_log.file);
    std::fflush(g_log.file);
    g_log.written += line.size() + 1;
}

}  // namespace

void set_level(Level level) {
    current_level() = level;
}

Level level() {
    return current_level();
}

const std::string& home() {
    static const std::string h = find_home();

    return h;
}

std::string tidy(std::string_view text) {
    const std::string& h = home();
    std::string out(text);

    // With no home folder known there is nothing to replace.
    if (h.empty()) {
        return out;
    }

    // Every place the folder's text appears is looked at, each search starting one past the last.
    for (std::size_t at = out.find(h); at != std::string::npos; at = out.find(h, at + 1)) {
        // Only the folder itself or a path in it ("/Users/ann" in "/Users/anna" is someone else).
        const std::size_t end = at + h.size();

        // These are the characters that can follow the folder in a path or a message.
        if (end == out.size() || out[end] == '/' || out[end] == '\\' || out[end] == ' '
            || out[end] == '"' || out[end] == '\'' || out[end] == ':' || out[end] == ','
            || out[end] == ')') {
            out.replace(at, h.size(), "~");
        }
    }

    return out;
}

void set_file(const char* path) {
    const std::scoped_lock hold(g_log.lock);

    open_file(path, "a");
}

fs::path session_file(const fs::path& dir, const std::string& name, int n) {
    // This session's file, number 0, has no number in its name.
    return n == 0 ? dir / (name + ".log") : dir / (name + "." + std::to_string(n) + ".log");
}

void rotate(const fs::path& dir, const std::string& name, int keep) {
    std::error_code ec;

    // With no earlier logs kept, the last one is removed rather than moved along.
    if (keep <= 0) {
        fs::remove(session_file(dir, name, 0), ec);
        return;
    }

    // The oldest kept log goes, to make room for the one behind it.
    fs::remove(session_file(dir, name, keep), ec);

    // Each log moves one number up, the oldest first, so none is written over.
    for (int n = keep - 1; n >= 0; --n) {
        const fs::path from = session_file(dir, name, n);

        // Fewer earlier runs than `keep` leave some numbers with no log.
        if (fs::exists(from, ec)) {
            fs::rename(from, session_file(dir, name, n + 1), ec);
        }
    }
}

bool open_session(const fs::path& dir, const std::string& name, int keep) {
    const std::scoped_lock hold(g_log.lock);

    // The old file is closed before the renames move it along.
    close_file();
    std::error_code ec;

    fs::create_directories(dir, ec);
    rotate(dir, name, keep);
    open_file(session_file(dir, name, 0).string().c_str(), "w");

    return g_log.file != nullptr;
}

void header(std::string_view line, bool write_it) {
    const std::string text = tidy(line);
    const std::scoped_lock hold(g_log.lock);

    g_log.header += text;
    g_log.header += '\n';
    // The crash handler's copy keeps what fits in its buffer.
    const std::size_t n = std::min(g_log.header.size(), sizeof(g_log.header_copy));

    std::copy_n(g_log.header.data(), n, g_log.header_copy);
    g_log.header_length = n;

    // A fact the log already gave in its own words is kept for crash reports only.
    if (write_it) {
        to_file(text);
    }
}

std::string header_text() {
    const std::scoped_lock hold(g_log.lock);

    return g_log.header;
}

void write(Level level, std::string_view message) {
    const std::scoped_lock hold(g_log.lock);

    // stderr gets the message as it came; %.*s takes its length as an int.
    std::fprintf(
        stderr, "[%s] %.*s\n", prefix(level), static_cast<int>(message.size()), message.data()
    );
#if defined(__ANDROID__)
    // The game's activity has a stderr that goes nowhere (a windowless program's is read by the
    // launcher): Android's log (logcat) has it too. Verbose and Debug both go as its debug level.
    const int priority = level == Level::Error  ? ANDROID_LOG_ERROR
                         : level == Level::Warn ? ANDROID_LOG_WARN
                         : level == Level::Info ? ANDROID_LOG_INFO
                                                : ANDROID_LOG_DEBUG;
    __android_log_print(
        priority, "OpenRAC", "%.*s", static_cast<int>(message.size()), message.data()
    );
#endif
    // The line kept in memory and written to the file has the home folder as ~.
    std::string line = "[";

    line += prefix(level);
    line += "] ";
    line += message;
    line = tidy(line);
    g_log.recent.push(line);

    // Past the file's size limit only warnings and errors go in; the rest stays on stderr.
    if (g_log.written >= kSessionFileLimit && level < Level::Warn) {
        // The file says once why its lines stop.
        if (!g_log.limit_told) {
            g_log.limit_told = true;
            to_file(
                "[warning] this session's log reached its limit: from here only warnings and "
                "errors are written "
                "to it (OPENRAC_LOG or a probe left on?)"
            );
        }

        return;
    }

    to_file(line);
}

void fatal(std::string_view message) {
    // The message is logged first, so the report's recent lines end with it.
    write(Level::Error, message);
    const std::string reason(message);

    crash::report(reason.c_str(), crash::Kind::Fatal);
    std::exit(1);
}

int file_descriptor() {
    return g_log.fd;
}

std::string_view header_for_crash() {
    return std::string_view(g_log.header_copy, g_log.header_length);
}

void recent_lines(void (*emit)(const char*, std::size_t, void*), void* context) {
    // Called once for each kept line, oldest first, on the caller's thread.
    g_log.recent.each([&](const char* text, std::size_t length) { emit(text, length, context); });
}

}  // namespace openrac::log
