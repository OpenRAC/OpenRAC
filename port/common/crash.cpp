// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The crash report (crash.h). Everything report() touches is set up by configure(): the folder's
// name, the program's, the version line, the time zone and the program's load address; it then
// formats with its own digits into fixed buffers and writes with write(). This file includes no
// header of the port's but its own, log.h and build_info.h (windows.h's macros clash with the
// port's names).

#include "common/crash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include "common/breadcrumbs.h"
#include "common/build_info.h"
#include "common/crash_symbols.h"
#include "common/log.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace openrac::crash {
namespace {

// ---- The system's calls, the same on each ----

#if defined(_WIN32)
// Writes `n` bytes of `s` to `fd`, in as many calls as it takes. Stops at the first error and
// reports none: a crash report has nowhere to report one.
void put_fd(int fd, const char* s, std::size_t n) {
    // Each write may take only part of what is left; go on until all of it is out.
    while (n > 0) {
        // _write takes an unsigned count, so write at most 64 KiB a call.
        const int done = _write(fd, s, static_cast<unsigned>(n > 0x10000 ? 0x10000 : n));

        // An error or a write that took nothing would loop for ever; give up instead.
        if (done <= 0) {
            return;
        }

        s += done;
        n -= static_cast<std::size_t>(done);
    }
}

// Creates `path` for writing and returns its descriptor, or -1. Fails if the file exists, so an
// earlier report is never overwritten.
int open_new(const char* path) {
    return _open(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
}

// Makes the folder `path`. A folder that exists, or any failure, is left for open_new() to find.
// Makes no parent folders.
void make_dir(const char* path) {
    _mkdir(path);
}

// Closes `fd`.
void close_fd(int fd) {
    _close(fd);
}

// The descriptor of stderr, which the C runtime opens as 2.
constexpr int kStderr = 2;
#else
// The POSIX forms of the four calls above, with the same contracts.
void put_fd(int fd, const char* s, std::size_t n) {
    // Each write may take only part of what is left; go on until all of it is out.
    while (n > 0) {
        const ssize_t done = ::write(fd, s, n);

        // An error or a write that took nothing would loop for ever; give up instead.
        if (done <= 0) {
            return;
        }

        s += done;
        n -= static_cast<std::size_t>(done);
    }
}

int open_new(const char* path) {
    // 0644: the owner reads and writes, others read.
    return ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
}

void make_dir(const char* path) {
    // 0755: the owner may change the folder, others may read it.
    ::mkdir(path, 0755);
}

void close_fd(int fd) {
    ::close(fd);
}

// The descriptor of stderr.
constexpr int kStderr = STDERR_FILENO;
#endif

// ---- What configure() prepared ----

char g_folder[1024] = {};         // where reports go, as the system names it
char g_folder_shown[1024] = {};   // the same with the home folder as ~
char g_program[128] = "openrac";  // the program's name, the default until configure()
char g_version[160] = {};         // "OpenRAC 0.7.0, commit f3df7852"
char g_session[64] = {};          // the session's id, the time it started
long g_offset = 0;                // the local time's offset from UTC, in seconds
std::uintptr_t g_base =
    0;  // where the program is loaded (to turn backtrace addresses into its own)
// What the game was doing; written by the game thread each frame, read by the report.
GameState g_state;
// The game's moby source; atomic, as the game may set it while another thread reports.
std::atomic<MobySource> g_moby_source{nullptr};
// 1 once a report has begun, so only the first fault writes one. Atomic: any thread may fault.
std::atomic<int> g_reporting{0};
// The path of the report file written; a folder name and a file name fit.
char g_written[1100] = {};
// The mods set_mods() was given; the array is the caller's and lasts the program.
const ModImage* g_mods = nullptr;
// How many `g_mods` holds.
int g_mod_count = 0;
// Where to read the running script mod's id; set once at startup, owned by the caller.
const char* const* g_running_script = nullptr;

// Copies `from` into `to`, cut to `size` bytes with its NUL. `size` is at least 1.
void copy(char* to, std::size_t size, const std::string& from) {
    // One byte is kept for the NUL, so a longer string is cut there.
    const std::size_t n = from.size() < size - 1 ? from.size() : size - 1;

    std::memcpy(to, from.data(), n);
    to[n] = '\0';
}

// ---- Writing to several files at once, through a small buffer ----

// A writer that sends the same bytes to up to three descriptors, through a 2 KiB buffer on the
// stack, so the report is written in few calls and allocates nothing.
//
// Flushes when destroyed. A descriptor below 0 is skipped.
class Out {
public:
    // Writes to the first `count` of `fds`; `fds` is copied, so it need not outlive the object.
    Out(const int* fds, int count) : m_count(count) {
        // Only three descriptors fit; any past them are not kept.
        for (int i = 0; i < count && i < 3; ++i) {
            m_fds[i] = fds[i];
        }
    }

    // Writes out what is still in the buffer.
    ~Out() { flush(); }

    // Appends `n` bytes of `s`, flushing whenever the buffer fills.
    Out& put(const char* s, std::size_t n) {
        // Copy as much as fits each time round, until all `n` bytes are in.
        while (n > 0) {
            // A full buffer goes out before more is copied in.
            if (m_len == sizeof(m_buf)) {
                flush();
            }

            const std::size_t room = sizeof(m_buf) - m_len;
            const std::size_t k = n < room ? n : room;

            std::memcpy(m_buf + m_len, s, k);
            m_len += k;
            s += k;
            n -= k;
        }

        return *this;
    }

    // Appends the NUL-terminated `s`, which must not be null.
    Out& str(const char* s) { return put(s, std::strlen(s)); }

    // Appends the text of `t`.
    Out& text(const Text& t) { return put(t.c_str(), t.size()); }

    // Writes the buffer to every descriptor and empties it.
    void flush() {
        // Each file gets the same bytes.
        for (int i = 0; i < m_count; ++i) {
            // A file that could not be opened is -1 and gets nothing.
            if (m_fds[i] >= 0) {
                put_fd(m_fds[i], m_buf, m_len);
            }
        }

        m_len = 0;
    }

    // Returns the descriptors written to; count() of them are in use.
    const int* fds() const { return m_fds; }

    // Returns how many descriptors were given.
    int count() const { return m_count; }

private:
    int m_fds[3] = {-1, -1, -1};  // The descriptors; -1 for none.
    int m_count = 0;              // How many were given.
    char m_buf[2048];             // Bytes not yet written; small enough for a signal stack.
    std::size_t m_len = 0;        // Bytes used in `m_buf`.
};

// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm): no library call, so it can
// run in a signal handler.
void civil(long long days, int& y, int& m, int& d) {
    // The algorithm counts from 0000-03-01, 719468 days before 1970-01-01; an era is 400 years
    // (146097 days), a year starts on 1 March, and its months are 153 days per five.
    days += 719468;
    const long long era = (days >= 0 ? days : days - 146096) / 146097;
    const long long doe = days - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    // The algorithm's months run March to February; turn them into 1 to 12.
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    // January and February belong to the next calendar year.
    y = static_cast<int>(yoe + era * 400 + (m <= 2 ? 1 : 0));
}

// Writes the last two decimal digits of `v` at `at`, with a leading zero. Writes no NUL.
void two(char* at, int v) {
    at[0] = static_cast<char>('0' + (v / 10) % 10);
    at[1] = static_cast<char>('0' + v % 10);
}

// A local date and time, each field as people write it (month 1 to 12).
struct Clock {
    int year, month, day, hour, minute, second;  // The date and the time of day.
};

// Returns the local date and time of `utc` seconds since 1970, `offset` seconds from UTC.
Clock clock_at(long long utc, long offset) {
    const long long local = utc + offset;
    // 86400 seconds in a day.
    long long days = local / 86400;
    long long rest = local % 86400;

    // C++ division rounds toward zero; a time before 1970 belongs to the day before.
    if (rest < 0) {
        rest += 86400;
        --days;
    }

    Clock c{};

    // Split the days into a date, and the rest into hours (3600 s), minutes (60 s) and seconds.
    civil(days, c.year, c.month, c.day);
    c.hour = static_cast<int>(rest / 3600);
    c.minute = static_cast<int>(rest / 60 % 60);
    c.second = static_cast<int>(rest % 60);

    return c;
}

// One float as "-123.45" (two decimals), without printf.
void decimal(Text& t, float f) {
    // A position read from damaged memory may be any bit pattern; name the ones that are not
    // numbers.
    if (std::isnan(f)) {
        t.str("nan");
        return;
    }

    // An infinity keeps its sign.
    if (std::isinf(f)) {
        t.str(f < 0 ? "-inf" : "inf");
        return;
    }

    // Write the sign, then work on the size alone.
    if (f < 0) {
        t.str("-");
        f = -f;
    }

    // A value of 1e15 or more is no real position; it is named rather than written out.
    if (f >= 1e15f) {
        t.str("huge");
        return;
    }

    // Round to hundredths, then write the whole part, a point and two digits.
    const long long hundredths = static_cast<long long>(static_cast<double>(f) * 100.0 + 0.5);
    t.dec(hundredths / 100).str(".");
    const int frac = static_cast<int>(hundredths % 100);
    char d[3] = {};

    two(d, frac);
    t.str(d);
}

// Writes the "Game:" line: the level, the mode, the frame, the hero, the moby being updated and the
// camera, each only when known. Asks the game's moby source, so it may read game memory.
void write_state(Out& out) {
    const GameState& s = g_state;
    Text t;

    t.str("Game:     ");

    // No frame sampled yet: the game has not run, so there is nothing else to say.
    if (s.frame < 0) {
        t.str("not started");
    } else {
        // Level -1 is the boot program, which has no level.
        if (s.level >= 0) {
            t.str("level ").dec(s.level);
        } else {
            t.str("no level (title or menus)");
        }

        // The mode, the hero and the camera are written only when the game read them.
        if (s.has_mode) {
            t.str(", game mode ").dec(static_cast<long long>(s.mode));
        }

        t.str(", frame ").dec(s.frame);

        // The hero's x, y and z.
        if (s.has_hero) {
            t.str(", hero at ");
            decimal(t, s.hero[0]);
            t.str(" ");
            decimal(t, s.hero[1]);
            t.str(" ");
            decimal(t, s.hero[2]);
        }

        Moby m;
        const MobySource source = g_moby_source.load(std::memory_order_relaxed);

        // Ask the game which moby was being updated; it may say none.
        if (source != nullptr && source(m)) {
            t.str(", updating moby class ").dec(m.oclass);

            // Only a placed moby has a uid.
            if (m.has_uid) {
                t.str(" uid ").dec(m.uid);
            }

            t.str(" at ");
            decimal(t, m.position[0]);
            t.str(" ");
            decimal(t, m.position[1]);
            t.str(" ");
            decimal(t, m.position[2]);
            // The game address as 8 hex digits, a full 32-bit word.
            t.str(" (").hex(m.address, 8).str(")");
        }

        // The camera's x, y and z.
        if (s.has_camera) {
            t.str(", camera at ");
            decimal(t, s.camera[0]);
            t.str(" ");
            decimal(t, s.camera[1]);
            t.str(" ");
            decimal(t, s.camera[2]);
        }
    }

    t.str("\n");
    out.text(t);
}

// The frames, taken once by capture() and written to each file from there.
void* g_frames[64];     // The return addresses, the newest first; 64 at most.
int g_frame_count = 0;  // How many of `g_frames` were taken.
// Captured once into process storage, keeping crash-stack use and every report copy bounded.
Breadcrumbs::Snapshot g_breadcrumbs;
std::size_t g_breadcrumb_count = 0;  // How many of `g_breadcrumbs` were taken.

// Takes the backtrace and the breadcrumbs into the globals above, for every part of the report to
// write the same ones. Runs on the thread that stopped.
void capture() {
    g_breadcrumb_count = breadcrumbs().snapshot(g_breadcrumbs);
#if defined(_WIN32)
    // Older Windows takes fewer than 63 frames a call, skipped ones included (documented:
    // CaptureStackBackTrace).
    g_frame_count = CaptureStackBackTrace(0, 62, g_frames, nullptr);
#else
    g_frame_count = backtrace(g_frames, 64);
#endif
}

// The library holding a code address: where the system loaded it, or null.
const void* module_base(const void* address) {
#if defined(_WIN32)
    HMODULE module = nullptr;

    // Find the module from the address, without adding a reference that would need freeing.
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(address),
            &module
        )
        != 0) {
        return module;
    }

    return nullptr;
#else
    Dl_info info{};

    // dladdr returns 0 for an address in no loaded library.
    return dladdr(address, &info) != 0 ? info.dli_fbase : nullptr;
#endif
}

// The mods loaded, and the frames of the backtrace that are in one of them (docs/port/MODS.md,
// section 7).
void write_mods(Out& out) {
    // A game run without mods says nothing about them.
    if (g_mod_count <= 0) {
        return;
    }

    // A script mod's code is not in the backtrace, so name it when one was running.
    if (g_running_script != nullptr && *g_running_script != nullptr) {
        out.str("\nA script of mod ")
            .str(*g_running_script)
            .str(" was running (its log lines say more).\n");
    }

    out.str("\nMods loaded (docs/port/MODS.md; Purist mode starts the game without them):\n");

    // One line per mod: its id, version and file.
    for (int m = 0; m < g_mod_count; ++m) {
        out.str("  ")
            .str(g_mods[m].id)
            .str(" ")
            .str(g_mods[m].version)
            .str(" (")
            .str(g_mods[m].file)
            .str(")\n");
    }

    // Name each frame of the backtrace that is in a mod's library.
    for (int i = 0; i < g_frame_count; ++i) {
        const void* base = module_base(g_frames[i]);

        // A frame in no library matches no mod.
        for (int m = 0; base != nullptr && m < g_mod_count; ++m) {
            // A library is known by the address it was loaded at.
            if (base == g_mods[m].base) {
                Text t;

                t.str("Frame ")
                    .dec(i)
                    .str(" is in mod ")
                    .str(g_mods[m].id)
                    .str(" (")
                    .str(g_mods[m].file)
                    .str("+");
                // The frame's offset in the library, as the mod's own symbols number it.
                t.hex(
                     reinterpret_cast<std::uintptr_t>(g_frames[i])
                     - reinterpret_cast<std::uintptr_t>(base)
                )
                    .str(")\n");
                out.text(t);
            }
        }
    }
}

// Writes the backtrace taken by capture(), each frame with its module and offset, and its function
// and source line where the symbols say; then where the program is loaded and the mods.
void write_backtrace(Out& out) {
    out.str("\nBacktrace (the newest call first):\n");
    // Flush before the frames: on POSIX backtrace_symbols_fd writes to the files itself.
    out.flush();
    void** frames = g_frames;
#if defined(_WIN32)
    // CaptureStackBackTrace counts in USHORT; the count is at most 62.
    const USHORT count = static_cast<USHORT>(g_frame_count);

    // One line per frame, the newest first.
    for (USHORT i = 0; i < count; ++i) {
        Text t;

        t.dec(i).str("  ");
        const auto address = reinterpret_cast<DWORD64>(frames[i]);
        HMODULE module = nullptr;
        char path[MAX_PATH];

        // Write the frame as module+offset when its module is known, else as a bare address.
        if (GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                    | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                static_cast<LPCSTR>(frames[i]),
                &module
            ) != 0
            && GetModuleFileNameA(module, path, static_cast<DWORD>(sizeof(path))) != 0) {
            const char* file = std::strrchr(path, '\\');

            t.str(file != nullptr ? file + 1 : path).str("+");
            t.hex(address - reinterpret_cast<DWORD64>(module));
        } else {
            t.hex(address);
        }

        symbols::Location location;

        // Add the function and source line from the PDB, each when it was found.
        if (symbols::locate(static_cast<std::uintptr_t>(address), location)) {
            // An empty name means the lookup found only a line.
            if (location.function[0]) {
                t.str(" ")
                    .str(location.function)
                    .str(" + ")
                    .dec(static_cast<long long>(location.displacement));
            }

            // Line 0 means no source line was found.
            if (location.line) {
                t.str(" (").str(location.file).str(":").dec(location.line).str(")");
            }
        }

        t.str("\n");
        out.text(t);
    }

    out.flush();
#else
    const int count = g_frame_count;

    // backtrace_symbols_fd writes to one descriptor, so call it for each file.
    for (int i = 0; i < out.count(); ++i) {
        // A file that could not be opened is -1 and gets nothing.
        if (out.fds()[i] >= 0) {
            backtrace_symbols_fd(frames, count, out.fds()[i]);
        }
    }
#endif
    // The load address lets a reader turn a frame's address into one in the program's symbols.
    if (g_base != 0) {
        Text t;

        t.str("(the program is loaded at ")
            .hex(g_base)
            .str("; less that, an address is the one in its symbols)\n");
        out.text(t);
    }

    write_mods(out);
}

// Writes the report's first lines: the reason, the kind, the time, the program and the game's
// state. `now` is the time in UTC seconds.
void write_head(Out& out, const char* reason, Kind kind, long long now) {
    // Room for "2026-10-17 14:03:22 +0200" and its NUL.
    char when[40];

    format_time(now, g_offset, when, sizeof(when));
    out.str("Reason:   ").str(reason).str("\n");
    out.str("Kind:     ").str(kind_name(kind)).str("\n");
    out.str("When:     ").str(when);

    // The session's start ties the report to its log; it is empty before configure().
    if (g_session[0] != '\0') {
        out.str(" (the session began ").str(g_session).str(")");
    }

    out.str("\n");
    out.str("Program:  ").str(g_program).str(", ").str(g_version).str("\n");
#if defined(_WIN32)
    out.str("Symbols:  ").str(symbols::status()).str("\n");
#endif
    write_state(out);
}

// Writes one line, indented, to the Out that `context` points at. The callback of
// log::recent_lines(), called on the reporting thread.
void emit_line(const char* text, std::size_t length, void* context) {
    auto* out = static_cast<Out*>(context);

    out->put("  ", 2).put(text, length).put("\n", 1);
}

// One Vulkan message kept for the report.
struct VulkanDiagnostic {
    std::atomic_flag busy = ATOMIC_FLAG_INIT;  // Set while a writer or the report holds the slot.
    std::uint64_t sequence = 0;                // The message's number plus 1; 0 for none yet.
    std::array<char, 1024> text{};             // The message, cut to 1 KiB; not NUL-terminated.
    std::size_t length = 0;                    // Bytes used in `text`.
};

// The last 64 Vulkan messages, a ring indexed by sequence. Any thread writes; the report reads.
constinit std::array<VulkanDiagnostic, 64> g_vulkan_diagnostics{};
// How many Vulkan messages have been noted; the next one's number.
constinit std::atomic<std::uint64_t> g_vulkan_sequence{0};

// Writes the Vulkan messages still in the ring, the oldest first.
void write_vulkan_diagnostics(Out& out) {
    const auto end = g_vulkan_sequence.load(std::memory_order_relaxed);

    // No Vulkan message noted, so no heading either.
    if (end == 0) {
        return;
    }

    out.str("\nVulkan diagnostics (oldest first):\n");
    const auto count = std::min<std::uint64_t>(end, g_vulkan_diagnostics.size());

    // Walk the last `count` numbers; each lives in its slot of the ring.
    for (auto sequence = end - count; sequence < end; ++sequence) {
        auto& entry = g_vulkan_diagnostics[sequence % g_vulkan_diagnostics.size()];

        // A slot being written right now is skipped rather than waited for.
        if (!entry.busy.test_and_set(std::memory_order_acquire)) {
            // The slot may hold a newer or older message than this number; write only a match.
            if (entry.sequence == sequence + 1) {
                emit_line(entry.text.data(), entry.length, &out);
            }

            entry.busy.clear(std::memory_order_release);
        }
    }
}

// Writes the report's end, which only the file gets: the Vulkan messages, the log's last lines and
// the session's header.
void write_tail(Out& out) {
    write_vulkan_diagnostics(out);
    out.str("\nThe log's last lines (the oldest first):\n");
    log::recent_lines(emit_line, &out);
    out.str("\nThe session:\n");
    const std::string_view header = log::header_for_crash();

    out.put(header.data(), header.size());
    out.str("==== end of the report ====\n");
}

// Names the counter behind an event; game ticks need not match the frontend's snapshot index.
const char* breadcrumb_value_label(BreadcrumbValue kind) {
    // Each kind gets its own label.
    switch (kind) {
        case BreadcrumbValue::Frame:  // a render snapshot
            return " frame=";
        case BreadcrumbValue::Level:  // a level ID
            return " level=";
        case BreadcrumbValue::Tick:  // a game tick
            return " tick=";
    }

    // A value outside the enumeration gets a plain label.

    return " value=";
}

// Emits the same captured timeline to the crash file, session log and stderr without allocating.
void write_breadcrumbs(Out& out) {
    // An early crash may precede the first instrumented game or render operation.
    if (g_breadcrumb_count == 0) {
        return;
    }

    out.str("\nRecent activity (oldest first; us since first retained event):\n");
    // Times are shown from the oldest event kept, in microseconds.
    const auto first = g_breadcrumbs[0].tick;

    // One line per event, the oldest first.
    for (std::size_t i = 0; i < g_breadcrumb_count; ++i) {
        const auto& entry = g_breadcrumbs[i];
        Text text;

        // The time since the first event (it fits a long long for any real run), then the trail.
        text.str("  +")
            .dec(static_cast<long long>(entry.tick - first))
            .str(entry.thread == BreadcrumbThread::Render ? " us [render] " : " us [main] ")
            .str(entry.message);

        // A loading level ID must not be mistaken for a captured render frame.
        if (entry.value >= 0) {
            text.str(breadcrumb_value_label(entry.kind)).dec(entry.value);
        }

        text.str("\n");
        out.text(text);
    }
}

}  // namespace

// ---- Text ----

Text& Text::str(const char* s) {
    // Copy until the end of `s` or until only the NUL's byte is left.
    while (s != nullptr && *s != '\0' && m_len + 1 < sizeof(m_buf)) {
        m_buf[m_len++] = *s++;
    }

    m_buf[m_len] = '\0';

    return *this;
}

Text& Text::dec(long long v) {
    // 24 bytes hold the 19 digits of a long long, a sign and the NUL.
    char digits[24];
    int n = 0;
    const bool negative = v < 0;

    // Negate in unsigned arithmetic, so the most negative value has a magnitude too.
    unsigned long long u =
        negative ? 0ull - static_cast<unsigned long long>(v) : static_cast<unsigned long long>(v);

    // Take the digits from the lowest up; the loop runs once for 0, so it writes "0".
    do {
        digits[n++] = static_cast<char>('0' + u % 10);
        u /= 10;
    } while (u != 0);

    // The sign goes after the highest digit, which is first once reversed.
    if (negative) {
        digits[n++] = '-';
    }

    char text[24];

    // Reverse the digits into reading order.
    for (int i = 0; i < n; ++i) {
        text[i] = digits[n - 1 - i];
    }

    text[n] = '\0';

    return str(text);
}

Text& Text::hex(std::uint64_t v, int digits) {
    // "0x", at most 16 digits and the NUL fit 24 bytes; `rev` holds the 16 digits reversed.
    char text[24] = "0x";
    char rev[17];
    int n = 0;

    // Take 4 bits a digit from the lowest up; the loop runs once for 0, so it writes "0".
    do {
        rev[n++] = "0123456789ABCDEF"[v & 15];
        v >>= 4;
    } while (v != 0 && n < 16);

    // Pad with zeros to `digits`, but never past the 16 a 64-bit value has.
    while (n < digits && n < 16) {
        rev[n++] = '0';
    }

    // Reverse the digits into reading order after the "0x" (2 bytes).
    for (int i = 0; i < n; ++i) {
        text[2 + i] = rev[n - 1 - i];
    }

    text[2 + n] = '\0';

    return str(text);
}

const char* kind_name(Kind kind) {
    // Each kind has the name the report's "Kind:" line shows.
    switch (kind) {
        case Kind::Signal:
            return "fault";
        case Kind::Exception:
            return "exception";
        case Kind::Fatal:
            return "fatal error";
        case Kind::Trap:
            return "game trap";
    }

    // A value outside the enumeration is shown as "?".
    return "?";
}

// ---- Times ----

void file_name(long long utc, long offset, char* out, std::size_t size) {
    const Clock c = clock_at(utc, offset);
    char name[] = "crash-0000-00-00_00-00-00.txt";

    // Fill each field's digits at its place in the pattern above.
    two(name + 6, c.year / 100);
    two(name + 8, c.year % 100);
    two(name + 11, c.month);
    two(name + 14, c.day);
    two(name + 17, c.hour);
    two(name + 20, c.minute);
    two(name + 23, c.second);

    // An empty buffer gets nothing, not even a NUL.
    if (size > 0) {
        // Cut the name to fit with its NUL.
        const std::size_t n = sizeof(name) - 1 < size - 1 ? sizeof(name) - 1 : size - 1;

        std::memcpy(out, name, n);
        out[n] = '\0';
    }
}

void format_time(long long utc, long offset, char* out, std::size_t size) {
    const Clock c = clock_at(utc, offset);
    char text[] = "0000-00-00 00:00:00 +0000";

    // Fill each field's digits at its place in the pattern above.
    two(text, c.year / 100);
    two(text + 2, c.year % 100);
    two(text + 5, c.month);
    two(text + 8, c.day);
    two(text + 11, c.hour);
    two(text + 14, c.minute);
    two(text + 17, c.second);
    // The offset is written as a sign, then hours and minutes of its size.
    const long a = offset < 0 ? -offset : offset;

    text[20] = offset < 0 ? '-' : '+';
    two(text + 21, static_cast<int>(a / 3600));
    two(text + 23, static_cast<int>(a / 60 % 60));

    // An empty buffer gets nothing, not even a NUL.
    if (size > 0) {
        // Cut the text to fit with its NUL.
        const std::size_t n = sizeof(text) - 1 < size - 1 ? sizeof(text) - 1 : size - 1;

        std::memcpy(out, text, n);
        out[n] = '\0';
    }
}

long local_offset() {
    // Read now as UTC fields, then have mktime read them as local time: the gap is the offset.
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    utc.tm_isdst = -1;  // mktime reads it as local time, its summer time found

    return static_cast<long>(now - std::mktime(&utc));
}

// ---- Set-up ----

void configure(
    const std::filesystem::path& folder, const std::string& program, const std::string& session
) {
    // Copy everything the report prints into fixed buffers now, while allocating is allowed.
    copy(g_folder, sizeof(g_folder), folder.string());
    copy(g_folder_shown, sizeof(g_folder_shown), log::tidy(folder.string()));
    copy(g_program, sizeof(g_program), program);
    copy(
        g_version,
        sizeof(g_version),
        std::string("OpenRAC ") + build_info::version() + ", commit " + build_info::commit()
    );
    copy(g_session, sizeof(g_session), session);
    g_offset = local_offset();
#if defined(_WIN32)
    // Load the symbols and note the program's load address before any fault.
    symbols::initialize();
    g_base = reinterpret_cast<std::uintptr_t>(GetModuleHandleA(nullptr));
#else
    // The first backtrace() loads what it unwinds with (glibc: libgcc_s), which allocates: here,
    // not in the handler.
    void* frames[4];

    // A few frames are enough to load the unwinder.
    backtrace(frames, 4);
    Dl_info info{};

    // The library holding configure() is the program itself; its base is the load address.
    if (dladdr(reinterpret_cast<void*>(&configure), &info) != 0) {
        g_base = reinterpret_cast<std::uintptr_t>(info.dli_fbase);
    }
#endif
}

void prepare_thread() {
#if !defined(_WIN32)
    thread_local bool done = false;

    // One alternate stack per thread; a second call keeps the first.
    if (done) {
        return;
    }

    done = true;
    constexpr std::size_t kSize = 256 * 1024;  // backtrace_symbols_fd and the report's buffers fit
    stack_t stack{};

    stack.ss_sp = std::malloc(kSize);  // kept for the thread's life
    stack.ss_size = kSize;
    stack.ss_flags = 0;

    // Without the memory the thread keeps the normal stack, and an overflow goes unreported.
    if (stack.ss_sp != nullptr) {
        sigaltstack(&stack, nullptr);
    }
#endif
}

void set_state(const GameState& s) {
    g_state = s;
}

const GameState& state() {
    return g_state;
}

void set_mods(const ModImage* mods, int count) {
    g_mods = mods;
    // No array means no mods, whatever the count says.
    g_mod_count = mods != nullptr ? count : 0;
}

void set_running_script(const char* const* current) {
    g_running_script = current;
}

void set_moby_source(MobySource source) {
    // Relaxed: only the pointer itself is shared, and it points at code.
    g_moby_source.store(source, std::memory_order_relaxed);
}

// ---- The report ----

void note_vulkan(std::string_view message) noexcept {
    // Each message takes the next number and the slot of the ring it lands on.
    const auto sequence = g_vulkan_sequence.fetch_add(1, std::memory_order_relaxed);
    auto& entry = g_vulkan_diagnostics[sequence % g_vulkan_diagnostics.size()];

    // A fault or a concurrent driver callback may interrupt a writer. Never wait for it.
    if (entry.busy.test_and_set(std::memory_order_acquire)) {
        return;
    }

    // A writer that took its number earlier but got the slot later leaves the newer message.
    if (entry.sequence < sequence + 1) {
        entry.length = std::min(message.size(), entry.text.size());

        // Copy the message, cut to the slot's size.
        for (std::size_t i = 0; i < entry.length; ++i) {
            const auto c = static_cast<unsigned char>(message[i]);

            // ASCII control characters (below 32, and DEL at 127) become spaces, so a message
            // stays on one line of the report.
            entry.text[i] = c < 32 || c == 127 ? ' ' : message[i];
        }

        entry.sequence = sequence + 1;
    }

    // Release the slot last, so the report that claims it sees the whole message.
    entry.busy.clear(std::memory_order_release);
}

void write_report(int fd, const char* reason, Kind kind, long long now) {
    const int fds[1] = {fd};
    Out out(fds, 1);

    out.str("==== OpenRAC crash report ====\n");
    write_head(out, reason, kind, now);
    // Take the backtrace here, as report() does before it writes.
    capture();
    write_backtrace(out);
    write_breadcrumbs(out);
    write_tail(out);
}

const char* report(const char* reason, Kind kind) {
    // Only the first caller reports; a fault while reporting, or on another thread, returns.
    if (g_reporting.exchange(1) != 0) {
        return nullptr;
    }

    capture();
    const long long now = static_cast<long long>(std::time(nullptr));
    int file = -1;

    // Before configure() there is no folder, so only the log and stderr get the report.
    if (g_folder[0] != '\0') {
        make_dir(g_folder);
        char name[64];

        file_name(now, g_offset, name, sizeof(name));

        // Try the time's name, then -2 to -10 after it, until a file is made that did not exist.
        for (int attempt = 0; attempt < 10 && file < 0; ++attempt) {
            Text path;

            path.str(g_folder).str("/");

            // The first try uses the plain name; the others add a number before ".txt".
            if (attempt == 0) {
                path.str(name);
            } else {
                // Two in one second (a fault while the first was reported cannot get here): -2...
                char stem[64];

                std::memcpy(stem, name, sizeof(stem));
                // Cut the 4 bytes of ".txt".
                stem[std::strlen(stem) - 4] = '\0';
                path.str(stem).str("-").dec(attempt + 1).str(".txt");
            }

            file = open_new(path.c_str());

            // Keep the path of the file made, to return and to name in the log.
            if (file >= 0) {
                std::memcpy(g_written, path.c_str(), path.size() + 1);
            }
        }
    }

    // The file gets the whole report; the session log and stderr the reason, the backtrace and the
    // state (the log has its own header and lines already).
    const int log_fd = log::file_descriptor();

    {
        const int fds[2] = {log_fd, kStderr};
        Out out(fds, 2);
        out.str("[error] ==== the program stopped: ").str(kind_name(kind)).str(" ====\n");
        write_head(out, reason, kind, now);
        write_backtrace(out);
        write_breadcrumbs(out);

        // Point the log's reader at the report file, with the folder shown as the player sees it.
        if (file >= 0) {
            const char* slash = std::strrchr(g_written, '/');

            // The file's name starts at the last '/', which the path always has.
            out.str("Crash report: ")
                .str(g_folder_shown)
                .str(slash != nullptr ? slash : "")
                .str("\n");
        }

        out.str("[error] ==== end of the crash ====\n");
    }

    // No file was made, so there is no path to return.
    if (file < 0) {
        return nullptr;
    }

    {
        const int fds[1] = {file};
        Out out(fds, 1);
        out.str("==== OpenRAC crash report ====\n");
        write_head(out, reason, kind, now);
        write_backtrace(out);
        write_breadcrumbs(out);
        write_tail(out);
    }
    close_fd(file);

    return g_written;
}

}  // namespace openrac::crash
