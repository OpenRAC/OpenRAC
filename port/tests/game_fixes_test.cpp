// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game fixes (game/common/fixes.h) of Ratchet & Clank's PAL disc, from port/game/rac1/differences.json
// as cmake/Differences.cmake wrote them (the configure checked the file itself): every fix the host C
// asks for is in the table; a default reaches its setting; the settings file switches one off and
// keeps it; the flag the code reads follows.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#include "fixes.h"
#include "openrac/game_host.h"
#include "settings.h"

// Stops the test at the first failed condition, printing its line and text.
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #c);                                        \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

namespace fs = std::filesystem;
using namespace openrac;

namespace {

// Returns the whole text of the file at `path`, or an empty string when it cannot be read.
std::string read(const fs::path& path) {
    const std::ifstream in(path);
    std::stringstream text;

    text << in.rdbuf();
    return text.str();
}

// Replaces the file at `path` with `text`.
void write(const fs::path& path, const std::string& text) {
    std::ofstream(path, std::ios::trunc) << text;
}

// An index outside the table reads the first row, is never on, sets nothing and has no flag; no
// key finds no fix (fixes.cpp, the range checks of fix, on, set and flag).
void test_an_index_outside_the_table() {
    const int past = fixes::count();

    CHECK(std::strcmp(fixes::fix(-1).key, fixes::fix(0).key) == 0);
    CHECK(std::strcmp(fixes::fix(past).key, fixes::fix(0).key) == 0);
    CHECK(!fixes::on(-1) && !fixes::on(past));
    fixes::set(past, true);
    CHECK(!fixes::on(past));
    CHECK(fixes::flag(-1) == nullptr && fixes::flag(past) == nullptr);
    CHECK(fixes::find(nullptr) == -1);
    // No key through the C entry is a key the table does not have: always on.
    CHECK(*openrac_game_fix(nullptr) == 1);
}

// reset puts every fix back to the table's default, after a set switched one off.
void test_reset_restores_the_defaults() {
    const int liquids = fixes::find("fix_wide_liquids");

    fixes::set(liquids, false);
    CHECK(!fixes::on(liquids) && *fixes::flag(liquids) == 0);
    fixes::reset();

    // Each fix is its table row's default again.
    for (int i = 0; i < fixes::count(); ++i) {
        CHECK(fixes::on(i) == fixes::fix(i).on);
    }
}

// rac1's wide-screen fixes are each in the table and on by default (on is the port's fix).
void test_the_wide_screen_fixes_are_in_the_table() {
    CHECK(fixes::count() >= 5);

    // Each of rac1's wide-screen fixes is in the table and on by default.
    for (const char* key :
         {"fix_wide_moby_effects",
          "fix_wide_nanotech_orbs",
          "fix_wide_liquids",
          "fix_wide_air_traffic",
          "fix_wide_fires",
          "fix_wide_barriers"}) {
        const int i = fixes::find(key);

        CHECK(i >= 0);
        CHECK(fixes::fix(i).on);
        CHECK(std::strlen(fixes::fix(i).name) > 0);
    }

    CHECK(fixes::find("fix_not_a_fix") < 0);
}

// Returns every fix key the shared rac1 host C asks for, through the call or the helper.
std::set<std::string> keys_the_host_asks_for() {
    std::set<std::string> asked;
    const std::regex call(R"re(openrac_game_fix\("([a-z0-9_]+)"\))re");
    const std::regex helper(R"re(wider_for\([^,]+,\s*"([a-z0-9_]+)"\s*[,)])re");

    // Each C file of the shared rac1 host is searched.
    for (const auto& entry : fs::directory_iterator(fs::path(OPENRAC_RAC1_HOST))) {
        // Only C files ask for fixes.
        if (entry.path().extension() != ".c") {
            continue;
        }

        const std::string text = read(entry.path());

        // Both ways the host asks for a fix: the call and the helper.
        for (const std::regex* re : {&call, &helper}) {
            // Each key the pattern finds is asked for.
            for (auto it = std::sregex_iterator(text.begin(), text.end(), *re);
                 it != std::sregex_iterator();
                 ++it) {
                asked.insert((*it)[1].str());
            }
        }
    }

    return asked;
}

// Every key the shared rac1 host C asks for is one of the table's (a typing mistake would read
// as always on). False, after printing the key, when one is not.
[[nodiscard]] bool test_the_host_asks_only_for_table_fixes() {
    const std::set<std::string> asked = keys_the_host_asks_for();

    CHECK(asked.count("fix_wide_moby_effects") == 1);
    CHECK(asked.count("fix_wide_liquids") == 1);
    CHECK(asked.count("fix_wide_nanotech_orbs") == 1);
    CHECK(asked.count("fix_wide_air_traffic") == 1);
    CHECK(asked.count("fix_wide_fires") == 1);
    CHECK(asked.count("fix_wide_barriers") == 1);

    // Each key asked for must be in the table.
    for (const std::string& key : asked) {
        // A key the table does not have is a typing mistake or a missing entry.
        if (fixes::find(key.c_str()) < 0) {
            std::fprintf(
                stderr,
                "the host C asks for %s, which differences.json does not have\n",
                key.c_str()
            );
            return false;
        }
    }

    return true;
}

// With no settings file the defaults hold, the flag the code reads says so, and a save writes
// every fix with its value. `liquids` is the C flag of fix_wide_liquids.
void test_the_defaults_are_read_and_saved(const fs::path& file, const unsigned char* liquids) {
    // No file: the defaults, and the flag the code reads says so.
    settings::load(file);
    CHECK(fixes::on(fixes::find("fix_wide_liquids")));
    CHECK(*liquids == 1);

    // Saved: every fix is written with its value.
    settings::save();
    const std::string saved = read(file);

    CHECK(saved.find("fix_wide_moby_effects = 1") != std::string::npos);
    CHECK(saved.find("fix_wide_liquids = 1") != std::string::npos);
}

// The settings file switches a fix off and keeps it off, through the flag the code reads; a
// value or key the port does not know changes nothing. `liquids` is the C flag of
// fix_wide_liquids.
void test_the_file_switches_a_fix_off(const fs::path& file, const unsigned char* liquids) {
    // Switched off in the file (as the launcher writes it): the console's behaviour, through the
    // same pointer; the other fixes keep their defaults; an unknown fix key is ignored.
    write(file, "aspect = 16:9\nfix_wide_liquids = 0\nfix_from_elsewhere = 0\n");
    settings::load(file);
    CHECK(*liquids == 0);
    CHECK(!fixes::on(fixes::find("fix_wide_liquids")));
    CHECK(fixes::on(fixes::find("fix_wide_moby_effects")));
    CHECK(settings::summary().find("as the console: fix_wide_liquids") != std::string::npos);

    // A value the port does not know: the default.
    write(file, "fix_wide_moby_effects = maybe\n");
    settings::load(file);
    CHECK(fixes::on(fixes::find("fix_wide_moby_effects")));

    // Off, saved and read again: still off.
    fixes::set(fixes::find("fix_wide_nanotech_orbs"), false);
    settings::save();
    CHECK(read(file).find("fix_wide_nanotech_orbs = 0") != std::string::npos);
    settings::load(file);
    CHECK(!fixes::on(fixes::find("fix_wide_nanotech_orbs")));
}

// Runs the tests in order; the first failed check stops the program with 1.
int run() {
    test_an_index_outside_the_table();
    test_reset_restores_the_defaults();
    test_the_wide_screen_fixes_are_in_the_table();

    // A key the table does not have fails the test at once, as the check did before.
    if (!test_the_host_asks_only_for_table_fixes()) {
        return 1;
    }

    const fs::path dir = fs::temp_directory_path() / "openrac_game_fixes_test";

    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / "rac1-pal.ini";
    const unsigned char* liquids = openrac_game_fix("fix_wide_liquids");

    CHECK(liquids != nullptr);
    test_the_defaults_are_read_and_saved(file, liquids);
    test_the_file_switches_a_fix_off(file, liquids);
    // A key the table does not have reads as the port's behaviour.
    CHECK(*openrac_game_fix("fix_not_a_fix") == 1);

    fs::remove_all(dir);
    std::puts("game fixes: ok");

    return 0;
}

}  // namespace

// Runs the tests; an exception from the file system or the settings fails the test.
int main() {
    // A thrown error stops the test with a message instead of leaving main.
    try {
        return run();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "game fixes test exception: %s\n", failure.what());
        return 1;
    }
}
