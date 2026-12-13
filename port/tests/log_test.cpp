// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The log's sessions and memory of last lines (common/log.h, common/line_ring.h) and the crash
// report's pieces (common/crash.h).

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "check.h"
#include "common/breadcrumbs.h"
#include "common/crash.h"
#include "common/line_ring.h"
#include "common/log.h"

namespace fs = std::filesystem;
using namespace openrac;

namespace {

// Returns the whole content of the file at `p`, or an empty string when it cannot be read.
std::string read(const fs::path& p) {
    const std::ifstream in(p, std::ios::binary);
    std::stringstream s;

    s << in.rdbuf();
    return s.str();
}

// Checks that the ring keeps only its newest lines and cuts each line to its byte limit.
void ring_keeps_the_last_lines() {
    log::LineRing<3, 8> ring;

    CHECK(ring.size() == 0);
    ring.push("one");
    ring.push("two");
    std::vector<std::string> seen;

    ring.each([&](const char* t, std::size_t n) { seen.emplace_back(t, n); });
    CHECK(seen.size() == 2 && seen[0] == "one" && seen[1] == "two");
    ring.push("three");
    ring.push("a line longer than eight");  // cut to 7 bytes
    seen.clear();
    ring.each([&](const char* t, std::size_t n) { seen.emplace_back(t, n); });
    CHECK(seen.size() == 3);
    CHECK(seen[0] == "two" && seen[1] == "three" && seen[2] == "a line ");
    ring.clear();
    CHECK(ring.size() == 0);
}

// Checks that opening a session moves the earlier logs along and drops the oldest past the kept
// count.
void sessions_rotate(const fs::path& dir) {
    // Six runs with five kept: the oldest goes, each other moves along one.
    for (int run = 1; run <= 7; ++run) {
        CHECK(log::open_session(dir, "openrac-test", 5));
        log::header(std::string("session ") + std::to_string(run));
        log::info("run {}", run);
    }

    log::set_file(nullptr);
    CHECK(read(log::session_file(dir, "openrac-test", 0)).find("run 7") != std::string::npos);
    CHECK(read(log::session_file(dir, "openrac-test", 0)).find("run 6") == std::string::npos);
    CHECK(read(log::session_file(dir, "openrac-test", 1)).find("run 6") != std::string::npos);
    CHECK(read(log::session_file(dir, "openrac-test", 5)).find("run 2") != std::string::npos);
    CHECK(!fs::exists(log::session_file(dir, "openrac-test", 6)));
}

// Checks that the home folder at the start of a path is shown as `~`, and only a whole folder.
void home_reads_tilde() {
    const std::string& h = log::home();

    // A machine with no home folder has nothing to shorten.
    if (h.empty()) {
        return;
    }

    CHECK(log::tidy(h + "/Library/x.log") == "~/Library/x.log");
    CHECK(log::tidy("--data " + h) == "--data ~");
    CHECK(log::tidy(h + "extra/y") == h + "extra/y");  // someone else's folder
}

// Checks the crash file name, the time with its zone offset and the small text builder.
void times_and_names() {
    char name[64];

    // 2026-10-17 12:03:22 UTC, shown two hours ahead.
    crash::file_name(1792238602LL, 7200, name, sizeof(name));
    CHECK(std::string(name) == "crash-2026-10-17_14-03-22.txt");
    char when[64];

    crash::format_time(1792238602LL, -18000, when, sizeof(when));
    CHECK(std::string(when) == "2026-10-17 07:03:22 -0500");
    crash::Text t;

    t.str("at ").hex(0x15F6A8, 8).str(" frame ").dec(-42);
    CHECK(std::string(t.c_str()) == "at 0x0015F6A8 frame -42");
}

// Opens the report's session with more log lines than it keeps, and fills both breadcrumb trails
// with the largest values and then the test's own entries.
void fill_session_and_trails(const fs::path& dir) {
    CHECK(log::open_session(dir, "openrac-report", 5));
    log::header("==== OpenRAC session ====");
    log::header("game     rac1-pal");

    // More lines than the report keeps, so the oldest fall out.
    for (int i = 0; i < 250; ++i) {
        log::info("line {}", i);
    }

    crash::configure(dir / "crashes", "openrac-test", "2026-10-17 14:00:00 +0200");
    // Large timestamps and frame IDs exercise the report's byte cap, not only short test values.
    constexpr auto kLargestFrame = std::numeric_limits<std::int64_t>::max();

    constexpr auto kClockStep =
        static_cast<std::uint64_t>(kLargestFrame) / crash::Breadcrumbs::kPerThread;

    // Fills every breadcrumb slot of both threads with the largest values.
    for (std::size_t i = 0; i < crash::Breadcrumbs::kPerThread; ++i) {
        // Each thread keeps its own trail.
        for (const auto thread : {crash::BreadcrumbThread::Main, crash::BreadcrumbThread::Render}) {
            crash::breadcrumbs().record(
                thread,
                "a deliberately long breadcrumb message that must remain bounded in the report",
                kLargestFrame,
                i * kClockStep
            );
        }
    }

    crash::breadcrumbs().record(crash::BreadcrumbThread::Main, "test queued", 1234, 100);
    crash::breadcrumbs().record(crash::BreadcrumbThread::Render, "test started", 1234, 200);
    crash::breadcrumbs().record(crash::BreadcrumbThread::Main, "test resumed", 1235, 300);
    crash::breadcrumbs().record(
        crash::BreadcrumbThread::Main, "test level load", 9, 400, crash::BreadcrumbValue::Level
    );
    crash::breadcrumbs().record(
        crash::BreadcrumbThread::Main, "test game tick", 1236, 500, crash::BreadcrumbValue::Tick
    );
}

// Sets a made-up game state, which the report prints on its "Game:" line, and the moby being
// updated. Returns the state, for the later reports that leave parts of it out.
crash::GameState set_game_state() {
    crash::GameState s;

    s.frame = 1234;
    s.level = 3;
    s.has_mode = true;
    s.mode = 2;
    s.has_hero = true;
    s.hero[0] = 101.25f;
    s.hero[1] = -7.5f;
    s.hero[2] = 33.0f;
    s.has_camera = true;
    s.camera[0] = 95.5f;
    s.camera[1] = -12.0f;
    s.camera[2] = 40.25f;
    crash::set_state(s);
    // The moby being updated, asked for while the report is written.
    crash::set_moby_source([](crash::Moby& m) {
        m.address = 0x00A1B200;
        m.oclass = 340;
        m.position[0] = 12.3f;
        m.position[1] = 45.6f;
        m.position[2] = 7.8f;
        m.has_uid = true;
        m.uid = 57;
        return true;
    });

    return s;
}

// Writes a report of the current state to `name` in `dir` and returns its text.
std::string written_report(const fs::path& dir, const char* name) {
    const fs::path out = dir / name;
#if defined(_WIN32)
    const int fd = _open(out.string().c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0644);
#else
    const int fd = ::open(out.string().c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
    CHECK(fd >= 0);
    crash::write_report(
        fd,
        "access at game address 0x7FFF0000, which is not mapped",
        crash::Kind::Signal,
        1792238602LL
    );
#if defined(_WIN32)
    _close(fd);
#else
    ::close(fd);
#endif

    return read(out);
}

// Checks the report's reason, kind, game line, backtrace, trails and the last log line.
void check_report_sections(const std::string& text) {
    CHECK(text.find("Reason:   access at game address 0x7FFF0000") != std::string::npos);
    CHECK(text.find("Kind:     fault") != std::string::npos);
    CHECK(
        text.find(
            "Game:     level 3, game mode 2, frame 1234, hero at 101.25 -7.50 33.00, updating moby "
            "class 340 "
            "uid 57 at 12.30 45.60 7.80 (0x00A1B200), camera at 95.50 -12.00 40.25\n"
        )
        != std::string::npos
    );
    CHECK(text.find("Backtrace") != std::string::npos);
    const auto trail = text.find("Recent activity");
    const auto queued = text.find("us [main] test queued frame=1234");
    const auto started = text.find("us [render] test started frame=1234");
    const auto resumed = text.find("us [main] test resumed frame=1235");

    CHECK(trail != std::string::npos);
    CHECK(queued < started && started < resumed && resumed != std::string::npos);
    CHECK(text.find("us [main] test level load level=9") != std::string::npos);
    CHECK(text.find("test level load frame=") == std::string::npos);
    CHECK(text.find("us [main] test game tick tick=1236") != std::string::npos);
    CHECK(text.find("test game tick frame=") == std::string::npos);
    // Measure the two 64-entry trails separately from any Vulkan diagnostics.
    const auto tail = text.find("The log's last lines", trail);
    const auto vulkan = text.find("Vulkan diagnostics", trail);

    CHECK(tail != std::string::npos);
    CHECK(std::min(tail, vulkan) - trail < std::size_t{16} * 1024);
#if defined(_WIN32)
    CHECK(text.find("Symbols:  ") != std::string::npos);

    // The symbol lookup is only checked when this machine verified it can do it.
    if (text.find("function and source-line lookup verified") != std::string::npos) {
        CHECK(text.find("log_test.cpp:") != std::string::npos);
    }
#endif
    CHECK(text.find("[info] line 249") != std::string::npos);
}

// Checks that a Vulkan note sits in its own section, before the log's last lines and not in them.
void check_vulkan_note(const fs::path& dir) {
    const auto level = log::level();

    log::set_level(log::Level::Info);
    const auto detail = std::string("test Vulkan failure ") + std::string(400, 'x') + " end";

    crash::note_vulkan(detail);
    const auto report = written_report(dir, "report_vulkan.txt");
    const auto diagnostics = report.find("Vulkan diagnostics");
    const auto recent = report.find("The log's last lines");

    CHECK(diagnostics != std::string::npos && diagnostics < report.find(detail));
    CHECK(report.find(detail) < recent);
    CHECK(report.find(detail, recent) == std::string::npos);
    log::set_level(level);
}

// Checks that with no moby being updated (or no uid) and no camera, the game line says only what
// is known. `s` is the state set_game_state set.
void check_reports_without_moby_or_camera(const fs::path& dir, crash::GameState s) {
    // No moby being updated (or no uid), no camera: only what is known.
    crash::set_moby_source([](crash::Moby& m) {
        m.address = 0x00A1B300;
        m.oclass = 7;
        return true;
    });
    CHECK(
        written_report(dir, "report_no_uid.txt")
            .find("33.00, updating moby class 7 at 0.00 0.00 0.00 (0x00A1B300), camera")
        != std::string::npos
    );
    crash::set_moby_source([](crash::Moby&) { return false; });
    s.has_camera = false;
    crash::set_state(s);
    CHECK(
        written_report(dir, "report_plain.txt")
            .find("Game:     level 3, game mode 2, frame 1234, hero at 101.25 -7.50 33.00\n")
        != std::string::npos
    );
    crash::set_moby_source(nullptr);
}

// Checks the first report's kept log lines, its session header and its end line.
void check_report_tail(const std::string& text) {
    CHECK(text.find("[info] line 49\n") == std::string::npos);  // 200 lines kept: 50..249
    CHECK(text.find("game     rac1-pal") != std::string::npos);
    CHECK(text.find("OpenRAC ") != std::string::npos);
    CHECK(text.find("==== end of the report ====") != std::string::npos);
}

// Checks the real report: one file in crashes/, written once, and named in the session's log.
void check_real_report(const fs::path& dir) {
    // The real thing: a file in crashes/, once.
    const char* written = crash::report("a test", crash::Kind::Trap);

    CHECK(written != nullptr);

    // The path is only read when a report was written.
    if (written != nullptr) {
        CHECK(fs::path(written).parent_path() == dir / "crashes");
        CHECK(read(written).find("Kind:     game trap") != std::string::npos);
    }

    CHECK(crash::report("again", crash::Kind::Trap) == nullptr);
    log::set_file(nullptr);
    CHECK(
        read(log::session_file(dir, "openrac-report", 0)).find("Crash report: ")
        != std::string::npos
    );
    CHECK(
        read(log::session_file(dir, "openrac-report", 0))
            .find("us [render] test started frame=1234")
        != std::string::npos
    );
}

// Checks that a crash report has each of its sections, with the game state, trails and log tail.
void report_has_every_section(const fs::path& dir) {
    fill_session_and_trails(dir);
    const crash::GameState s = set_game_state();
    const std::string text = written_report(dir, "report.txt");

    check_report_sections(text);
    check_vulkan_note(dir);
    check_reports_without_moby_or_camera(dir, s);
    check_report_tail(text);
    check_real_report(dir);
}

// Checks that a capped message is allowed the given number of times and then never again.
void capped_says_it_so_many_times() {
    log::Capped told(2);

    CHECK(told());
    CHECK(told());
    CHECK(!told());
    CHECK(!told());
    log::Capped never(0);

    CHECK(!never());
}

}  // namespace

// Runs the tests in a fresh temporary folder and removes it at the end.
int main() {
    const fs::path dir =
        fs::temp_directory_path() / ("openrac_log_test_" + std::to_string(std::rand()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    ring_keeps_the_last_lines();
    capped_says_it_so_many_times();
    sessions_rotate(dir);
    home_reads_tilde();
    times_and_names();
    report_has_every_section(dir);
    fs::remove_all(dir);

    return test::result();
}
