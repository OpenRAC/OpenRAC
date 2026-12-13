// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a crash report holds (common/crash.h): the file report() writes, and the part of it that
// goes to the session log and stderr. Each case runs in a child process (fork), so it has its own
// copy of the report's globals and report() runs once there; the parent reads what the child left.
//
// A characterisation test (docs/CODING_CONVENTIONS.md 24.2): the expected texts pin the reports
// written before crash.cpp was split up, so the refactor can be shown to keep them. The parts that
// change with each run are replaced before comparing: the time (checked against the file's name),
// the backtrace's frames and the offsets of the frames found in a mod. POSIX only: Windows has no
// fork.

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "common/breadcrumbs.h"
#include "common/build_info.h"
#include "common/crash.h"
#include "common/log.h"
#include "tests/check.h"

namespace {

#if !defined(_WIN32)

namespace fs = std::filesystem;
using namespace openrac;

// What a child exits with when report() did not do what the case expects of it.
constexpr int kUnexpected = 3;
// The ring of Vulkan messages keeps this many (crash.h, note_vulkan()).
constexpr int kVulkanKept = 64;
// The longest program name and session id the report keeps: crash.cpp's buffers less the NUL.
constexpr std::size_t kProgramKept = 128 - 1;
constexpr std::size_t kSessionKept = 64 - 1;
// The longest Vulkan message the ring keeps (crash.cpp: 1 KiB a slot).
constexpr std::size_t kVulkanMessageKept = 1'024;

// Returns the case's own empty folder under the system's temporary one.
fs::path scratch(const std::string& name) {
    const fs::path dir = fs::temp_directory_path()
                         / ("openrac_crash_report_test_" + std::to_string(getpid())) / name;

    fs::remove_all(dir);
    fs::create_directories(dir);

    return dir;
}

// Returns the whole file at `path`, or an empty string when it cannot be read.
std::string read(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::ostringstream text;

    text << in.rdbuf();

    return text.str();
}

// Runs `body` in a child with its stderr sent to `<dir>/stderr.txt`; returns the child's exit
// status, or -1 when it did not exit (a signal killed it).
int run_child(int (*body)(const fs::path& dir), const fs::path& dir) {
    const pid_t pid = fork();

    // The child leaves with _exit, so the parent's buffers and atexit work are not run twice.
    if (pid == 0) {
        const fs::path err = dir / "stderr.txt";
        const int fd = ::open(err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);

        // Without the file the child's stderr stays the terminal; the checks then fail.
        if (fd >= 0) {
            dup2(fd, STDERR_FILENO);
            close(fd);
        }

        _exit(body(dir));
    }

    int status = 0;

    // A failed fork or wait is a failed case.
    if (pid < 0 || waitpid(pid, &status, 0) != pid) {
        return -1;
    }

    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Returns the files in `folder`, sorted by name; none when it does not exist.
std::vector<fs::path> files_in(const fs::path& folder) {
    std::vector<fs::path> files;
    std::error_code error;

    // A folder never made lists nothing.
    for (const auto& entry : fs::directory_iterator(folder, error)) {
        files.push_back(entry.path());
    }

    std::sort(files.begin(), files.end());

    return files;
}

// Returns the one report in `<dir>/crashes`, or an empty path (and a failed check) for none or
// several.
fs::path only_report(const fs::path& dir) {
    const std::vector<fs::path> files = files_in(dir / "crashes");

    CHECK(files.size() == 1);

    return files.size() == 1 ? files[0] : fs::path();
}

// Returns where the system loaded the test program, which holds crash.cpp: the report's load
// address, and the base of the made-up mod whose library is the program itself.
const void* program_base() {
    Dl_info info{};

    // dladdr returns 0 for an address in no loaded library.
    if (dladdr(reinterpret_cast<void*>(&crash::configure), &info) == 0) {
        return nullptr;
    }

    return info.dli_fbase;
}

// Returns the report's line naming the program's load address: "0x" and capital hex digits.
std::string loaded_line() {
    char base[32];

    std::snprintf(
        base, sizeof(base), "0x%" PRIXPTR, reinterpret_cast<std::uintptr_t>(program_base())
    );

    return std::string("(the program is loaded at ") + base
           + "; less that, an address is the one in its symbols)\n";
}

// Returns "OpenRAC <version>, commit <commit>", as the Program line has it.
std::string version() {
    return std::string("OpenRAC ") + build_info::version() + ", commit " + build_info::commit();
}

// Replaces each backtrace's frames (the lines after its heading, up to an empty line, the load
// address, or the log's end line) with "<frames>"; "<no frames>" when there are none.
std::string mask_frames(std::string text) {
    const std::string heading = "Backtrace (the newest call first):\n";
    std::size_t at = text.find(heading);

    // Each copy of the report (the file, the log, stderr) has one backtrace.
    while (at != std::string::npos) {
        const std::size_t first = at + heading.size();
        std::size_t end = first;

        // A frame is a line of its own; stop at the first line that is not one.
        while (end < text.size() && text[end] != '\n'
               && text.compare(end, 26, "(the program is loaded at ") != 0
               && text.compare(end, 7, "[error]") != 0) {
            const std::size_t newline = text.find('\n', end);

            end = newline == std::string::npos ? text.size() : newline + 1;
        }

        text.replace(first, end - first, end > first ? "<frames>\n" : "<no frames>\n");
        at = text.find(heading, first);
    }

    return text;
}

// Returns `text` with the parts that change with each run replaced (the file comment), and the
// first time written ("2026-10-17 14:03:22") in `when`.
std::string normalize(const std::string& text, std::string* when = nullptr) {
    const std::regex time("When:     ([0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2})");

    const std::regex mod_frames(
        "(Frame [0-9]+ is in mod testmod \\(libtestmod\\.so\\+0x[0-9A-F]+\\)\n)+"
    );
    std::smatch match;

    // The caller compares the time with the file's name.
    if (when != nullptr && std::regex_search(text, match, time)) {
        *when = match[1].str();
    }

    const std::string timeless = std::regex_replace(text, time, "When:     <time>");

    return std::regex_replace(mask_frames(timeless), mod_frames, "<mod frames>\n");
}

// Returns the file name report() gives a report written at `when`: "crash-<date>_<time>.txt".
std::string name_for(std::string when) {
    // The name has '_' between the date and the time, and '-' between the time's fields.
    for (char& c : when) {
        // A space is the gap between the date and the time.
        if (c == ' ') {
            c = '_';
        } else if (c == ':') {
            // A colon is between two of the time's fields.
            c = '-';
        }
    }

    return "crash-" + when + ".txt";
}

// Returns the part of `text` from the "the program stopped" line to the "end of the crash" one.
std::string crash_block(const std::string& text) {
    const std::string last = "[error] ==== end of the crash ====\n";
    const std::size_t first = text.find("[error] ==== the program stopped");
    const std::size_t end = text.find(last, first);

    // A block not found compares unequal to every expected one.
    if (first == std::string::npos || end == std::string::npos) {
        return "<no crash block>";
    }

    return text.substr(first, end + last.size() - first);
}

// Writes the report on a fault: the handler the port's runtime installs does the same.
void report_fault(int signal) {
    crash::Text reason;

    reason.str("test fault, signal ").dec(signal);
    _exit(crash::report(reason.c_str(), crash::Kind::Signal) != nullptr ? 0 : kUnexpected);
}

// The moby the full case's game says it was updating.
bool updating_moby(crash::Moby& m) {
    m.address = 0x00A1'B200;
    m.oclass = 340;
    m.position[0] = 12.3f;
    m.position[1] = 45.6f;
    m.position[2] = 7.8f;
    m.has_uid = true;
    m.uid = 57;

    return true;
}

// Returns a state with everything known: a level, the mode, the hero and the camera.
crash::GameState full_state() {
    crash::GameState s;

    s.frame = 1'234;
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

    return s;
}

// The child of the full case: sets everything a report reads, then faults; the handler reports.
int fault_with_everything_set(const fs::path& dir) {
    static const crash::ModImage mods[] = {
        {"testmod", "1.2.0", "libtestmod.so", program_base()},
        {"othermod", "0.1", "libothermod.so", nullptr},
    };
    static const char* script = "scriptmod";

    log::open_session(dir, "session", 1);
    log::header("==== OpenRAC session ====");
    log::header("game     rac1-pal");
    log::info("first line");
    log::warn("second line");
    crash::configure(dir / "crashes", "openrac-test", "2026-10-17 14:00:00 +0000");
    crash::prepare_thread();
    crash::set_state(full_state());
    crash::set_moby_source(updating_moby);
    crash::set_mods(mods, 2);
    crash::set_running_script(&script);
    crash::note_vulkan("validation: first\nsecond");

    using crash::BreadcrumbThread;
    using crash::BreadcrumbValue;
    crash::breadcrumbs()
        .record(BreadcrumbThread::Main, "loading level", 3, 1'000, BreadcrumbValue::Level);
    crash::breadcrumbs().record(BreadcrumbThread::Render, "frame drawn", 42, 1'100);
    crash::breadcrumbs()
        .record(BreadcrumbThread::Main, "game tick", 7, 1'200, BreadcrumbValue::Tick);
    crash::breadcrumbs().record(BreadcrumbThread::Main, "no value", -1, 1'300);

    struct sigaction action{};

    action.sa_handler = report_fault;
    action.sa_flags = SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, nullptr);
    raise(SIGSEGV);

    // The handler leaves first; reaching here means it did not run.
    return kUnexpected;
}

// Returns the full case's lines after the report's first line: reason, kind, time, program, game.
std::string full_head() {
    return "Reason:   test fault, signal " + std::to_string(SIGSEGV)
           + "\n"
             "Kind:     fault\n"
             "When:     <time> +0000 (the session began 2026-10-17 14:00:00 +0000)\n"
             "Program:  openrac-test, "
           + version()
           + "\n"
             "Game:     level 3, game mode 2, frame 1234, hero at 101.25 -7.50 33.00, updating "
             "moby class 340 uid 57 at 12.30 45.60 7.80 (0x00A1B200), camera at 95.50 -12.00 "
             "40.25\n";
}

// Returns the full case's backtrace, mods and recent activity, which every copy has.
std::string full_trail() {
    return "\nBacktrace (the newest call first):\n<frames>\n" + loaded_line()
           + "\nA script of mod scriptmod was running (its log lines say more).\n"
             "\nMods loaded (docs/port/MODS.md; Purist mode starts the game without them):\n"
             "  testmod 1.2.0 (libtestmod.so)\n"
             "  othermod 0.1 (libothermod.so)\n"
             "<mod frames>\n"
             "\nRecent activity (oldest first; us since first retained event):\n"
             "  +0 us [main] loading level level=3\n"
             "  +100 us [render] frame drawn frame=42\n"
             "  +200 us [main] game tick tick=7\n"
             "  +300 us [main] no value\n";
}

// A fault with every source set writes a file with each section, in order, holding those values.
void test_a_fault_report_holds_every_section() {
    const fs::path dir = scratch("fault_file");

    CHECK(run_child(fault_with_everything_set, dir) == 0);
    const fs::path file = only_report(dir);
    std::string when;
    const std::string text = normalize(read(file), &when);

    const std::string expected = "==== OpenRAC crash report ====\n" + full_head() + full_trail()
                                 + "\nVulkan diagnostics (oldest first):\n"
                                   "  validation: first second\n"
                                   "\nThe log's last lines (the oldest first):\n"
                                   "  [info] first line\n"
                                   "  [warning] second line\n"
                                   "\nThe session:\n"
                                   "==== OpenRAC session ====\n"
                                   "game     rac1-pal\n"
                                   "==== end of the report ====\n";

    CHECK(text == expected);
    CHECK(file.filename().string() == name_for(when));
}

// The session log and stderr get the same head and trail as the file, and the file's path.
void test_the_log_and_stderr_get_the_head_and_the_trail() {
    const fs::path dir = scratch("fault_log");

    CHECK(run_child(fault_with_everything_set, dir) == 0);
    const fs::path file = only_report(dir);

    const std::string log_block =
        crash_block(normalize(read(log::session_file(dir, "session", 0))));
    const std::string err_block = crash_block(normalize(read(dir / "stderr.txt")));

    const std::string expected =
        "[error] ==== the program stopped: fault ====\n" + full_head() + full_trail()
        + "Crash report: " + log::tidy((dir / "crashes").string()) + "/" + file.filename().string()
        + "\n[error] ==== end of the crash ====\n";

    CHECK(log_block == expected);
    CHECK(err_block == expected);
}

// The child of the bare case: configured with no session, nothing else set, reports twice.
int stop_with_nothing_set(const fs::path& dir) {
    static const char* script = "scriptmod";

    crash::configure(dir / "crashes", "openrac-test", "");
    // A script mod running counts only when mods are listed; a null array lists none.
    crash::set_running_script(&script);
    crash::set_mods(nullptr, 5);
    const char* first = crash::report("plain stop", crash::Kind::Fatal);
    const char* second = crash::report("second stop", crash::Kind::Fatal);

    return first != nullptr && second == nullptr ? 0 : kUnexpected;
}

// With nothing set the report says the game had not started and leaves out the optional sections;
// a second report writes nothing.
void test_a_report_with_nothing_set_is_short() {
    const fs::path dir = scratch("bare");

    CHECK(run_child(stop_with_nothing_set, dir) == 0);
    const std::string text = normalize(read(only_report(dir)));

    const std::string expected = "==== OpenRAC crash report ====\n"
                                 "Reason:   plain stop\n"
                                 "Kind:     fatal error\n"
                                 "When:     <time> +0000\n"
                                 "Program:  openrac-test, "
                                 + version()
                                 + "\n"
                                   "Game:     not started\n"
                                   "\nBacktrace (the newest call first):\n<frames>\n"
                                 + loaded_line()
                                 + "\nThe log's last lines (the oldest first):\n"
                                   "\nThe session:\n"
                                   "==== end of the report ====\n";

    CHECK(text == expected);
    CHECK(read(dir / "stderr.txt").find("second stop") == std::string::npos);
}

// The child of the early case: reports before configure().
int stop_before_configure(const fs::path&) {
    return crash::report("early stop", crash::Kind::Trap) == nullptr ? 0 : kUnexpected;
}

// Before configure() no file is made; stderr gets the head with the default program name, no
// version, and no load address.
void test_a_report_before_configure_makes_no_file() {
    const fs::path dir = scratch("early");

    CHECK(run_child(stop_before_configure, dir) == 0);
    CHECK(files_in(dir / "crashes").empty());
    const std::string block = crash_block(normalize(read(dir / "stderr.txt")));

    CHECK(
        block
        == "[error] ==== the program stopped: game trap ====\n"
           "Reason:   early stop\n"
           "Kind:     game trap\n"
           "When:     <time> +0000\n"
           "Program:  openrac, \n"
           "Game:     not started\n"
           "\nBacktrace (the newest call first):\n<frames>\n"
           "[error] ==== end of the crash ====\n"
    );
}

// The odd case's moby: no uid, at positions rounded half up.
bool odd_moby(crash::Moby& m) {
    m.address = 0x10;
    m.oclass = 7;
    m.position[0] = 65'536.0f;
    m.position[1] = 0.125f;
    m.position[2] = -2.5f;

    return true;
}

// The child of the odd case: positions that are no number or too large, in the boot program.
int stop_with_odd_positions(const fs::path& dir) {
    crash::GameState s;

    s.frame = 0;
    s.has_hero = true;
    s.hero[0] = std::numeric_limits<float>::quiet_NaN();
    s.hero[1] = -std::numeric_limits<float>::infinity();
    s.hero[2] = std::numeric_limits<float>::infinity();
    s.has_camera = true;
    s.camera[0] = 1e15f;
    s.camera[1] = -1e15f;
    s.camera[2] = -0.004f;
    crash::configure(dir / "crashes", "openrac-test", "");
    crash::set_state(s);
    crash::set_moby_source(odd_moby);

    return crash::report("odd values", crash::Kind::Exception) != nullptr ? 0 : kUnexpected;
}

// A position that is not a number, infinite or of 1e15 or more is named; the rest has two
// decimals, rounded half up, with the sign kept for a negative that rounds to zero.
void test_positions_that_are_not_real_are_named() {
    const fs::path dir = scratch("odd");

    CHECK(run_child(stop_with_odd_positions, dir) == 0);
    const std::string text = read(only_report(dir));

    CHECK(text.find("\nKind:     exception\n") != std::string::npos);
    CHECK(
        text.find(
            "\nGame:     no level (title or menus), frame 0, hero at nan -inf inf, updating moby "
            "class 7 at 65536.00 0.13 -2.50 (0x00000010), camera at huge -huge -0.00\n"
        )
        != std::string::npos
    );
}

// How many events the many-breadcrumbs child records on the main thread: two rings' worth and one.
constexpr std::size_t kManyCrumbs = crash::Breadcrumbs::kPerThread * 2 + 1;

// The child of the many-breadcrumbs case: records kManyCrumbs events, 10 us apart.
int stop_after_many_breadcrumbs(const fs::path& dir) {
    crash::configure(dir / "crashes", "openrac-test", "");

    // Event i has the value i at the time 10 * i.
    for (std::size_t i = 0; i < kManyCrumbs; ++i) {
        crash::breadcrumbs()
            .record(crash::BreadcrumbThread::Main, "crumb", static_cast<std::int64_t>(i), i * 10);
    }

    return crash::report("many crumbs", crash::Kind::Signal) != nullptr ? 0 : kUnexpected;
}

// Only a thread's last kPerThread events are listed, timed from the oldest one kept.
void test_many_breadcrumbs_keep_the_last() {
    const fs::path dir = scratch("crumbs");

    CHECK(run_child(stop_after_many_breadcrumbs, dir) == 0);
    const std::string text = read(only_report(dir));
    const std::size_t first = kManyCrumbs - crash::Breadcrumbs::kPerThread;
    std::string expected = "\nRecent activity (oldest first; us since first retained event):\n";

    // The events kept, from `first` on, each 10 us after the one before.
    for (std::size_t i = first; i < kManyCrumbs; ++i) {
        expected += "  +" + std::to_string((i - first) * 10)
                    + " us [main] crumb frame=" + std::to_string(i) + "\n";
    }

    expected += "\nThe log's last lines";
    CHECK(text.find(expected) != std::string::npos);
}

// The child of the long-texts case: a program name, a session, a breadcrumb and a Vulkan message
// longer than the report keeps.
int stop_with_long_texts(const fs::path& dir) {
    crash::configure(dir / "crashes", std::string(200, 'p'), std::string(100, 's'));
    crash::breadcrumbs().record(crash::BreadcrumbThread::Main, std::string(100, 'b'), -1, 0);
    crash::note_vulkan(std::string(1'100, 'v'));

    return crash::report("long texts", crash::Kind::Signal) != nullptr ? 0 : kUnexpected;
}

// Texts longer than the report's buffers are cut to them.
void test_long_texts_are_cut() {
    const fs::path dir = scratch("long");

    CHECK(run_child(stop_with_long_texts, dir) == 0);
    const std::string text = read(only_report(dir));
    const std::string program = "\nProgram:  " + std::string(kProgramKept, 'p') + ", OpenRAC ";
    const std::string session = "(the session began " + std::string(kSessionKept, 's') + ")\n";

    const std::string crumb =
        "  +0 us [main] " + std::string(crash::Breadcrumbs::kMessageSize - 1, 'b') + "\n";
    const std::string vulkan = "\n  " + std::string(kVulkanMessageKept, 'v') + "\n";

    CHECK(text.find(program) != std::string::npos);
    CHECK(text.find(session) != std::string::npos);
    CHECK(text.find(crumb) != std::string::npos);
    CHECK(text.find(vulkan) != std::string::npos);
}

// The child of the Vulkan case: notes more messages than the ring keeps.
int stop_after_many_vulkan_messages(const fs::path& dir) {
    crash::configure(dir / "crashes", "openrac-test", "");

    // Message i says its number.
    for (int i = 0; i < kVulkanKept + 6; ++i) {
        crash::note_vulkan("message " + std::to_string(i));
    }

    return crash::report("many messages", crash::Kind::Signal) != nullptr ? 0 : kUnexpected;
}

// Only the last kVulkanKept Vulkan messages are listed, the oldest first.
void test_the_vulkan_ring_keeps_the_last() {
    const fs::path dir = scratch("vulkan");

    CHECK(run_child(stop_after_many_vulkan_messages, dir) == 0);
    const std::string text = read(only_report(dir));
    std::string expected = "\nVulkan diagnostics (oldest first):\n";

    // The six oldest fell out of the ring.
    for (int i = 6; i < kVulkanKept + 6; ++i) {
        expected += "  message " + std::to_string(i) + "\n";
    }

    expected += "\nThe log's last lines";
    CHECK(text.find(expected) != std::string::npos);
}

// The child of the taken-name case: reports into a folder where the time's names are taken.
int stop_where_names_are_taken(const fs::path& dir) {
    crash::configure(dir / "crashes", "openrac-test", "");

    return crash::report("name taken", crash::Kind::Signal) != nullptr ? 0 : kUnexpected;
}

// Checks the numbered report `file`, named `name`, in `<dir>/crashes`: the name it took is there
// too, and it holds the child's reason.
void check_numbered_report(const fs::path& dir, const fs::path& file, const std::string& name) {
    CHECK(fs::exists(dir / "crashes" / (name.substr(0, name.size() - 6) + ".txt")));
    CHECK(read(file).find("Reason:   name taken\n") != std::string::npos);
}

// A report whose name is taken gets "-2" before ".txt".
void test_a_taken_name_gets_a_number() {
    const fs::path dir = scratch("taken");

    const long long now = static_cast<long long>(std::time(nullptr));

    fs::create_directories(dir / "crashes");

    // Take the names of the next ten seconds, so the child's one is taken however slow it is.
    for (long long second = now; second < now + 10; ++second) {
        char name[64];

        crash::file_name(second, 0, name, sizeof(name));
        std::ofstream(dir / "crashes" / name) << "taken";
    }

    CHECK(run_child(stop_where_names_are_taken, dir) == 0);
    const std::vector<fs::path> files = files_in(dir / "crashes");
    int numbered = 0;

    // The one file not made here is the report, named after a taken one.
    for (const fs::path& file : files) {
        const std::string name = file.filename().string();

        // Only the report has the number.
        if (name.size() > 6 && name.compare(name.size() - 6, 6, "-2.txt") == 0) {
            ++numbered;
            check_numbered_report(dir, file, name);
        }
    }

    CHECK(files.size() == 11);
    CHECK(numbered == 1);
}

#endif

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): a throw fails the test through std::terminate.
int main() {
#if !defined(_WIN32)
    // UTC, so every report's time ends in +0000.
    setenv("TZ", "UTC0", 1);
    tzset();
    test_a_fault_report_holds_every_section();
    test_the_log_and_stderr_get_the_head_and_the_trail();
    test_a_report_with_nothing_set_is_short();
    test_a_report_before_configure_makes_no_file();
    test_positions_that_are_not_real_are_named();
    test_many_breadcrumbs_keep_the_last();
    test_long_texts_are_cut();
    test_the_vulkan_ring_keeps_the_last();
    test_a_taken_name_gets_a_number();
    std::filesystem::remove_all(
        std::filesystem::temp_directory_path()
        / ("openrac_crash_report_test_" + std::to_string(getpid()))
    );
#endif

    // Windows has no fork, and report() runs once a process: nothing here is checked there.
    return openrac::test::result();
}
