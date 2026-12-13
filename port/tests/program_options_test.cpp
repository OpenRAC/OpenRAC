// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the game program's command line (game/common/program/options.h): what each option sets,
// the defaults parse fills in, the folders derived from --data, and the line the log writes back.
// The game is rac1-pal (tests/program_options_stubs/game.c); --control and --moby-states only
// record that they were asked for (the functions below).
//
// These tests pin today's behaviour for the refactor of game/common/program (24.2): odd parts are
// kept as they are (--keep-going sets the default, a number that does not parse throws, a quote
// inside a quoted argument is not escaped).

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "openrac/game_host.h"
#include "program/control.h"
#include "program/moby_states.h"
#include "program/options.h"
#include "tests/check.h"

namespace {

// What --control and --moby-states asked for.
struct Requests {
    bool control = false;               // True once --control asked for the control.
    std::filesystem::path moby_states;  // The file --moby-states asked for.
    long moby_states_ticks = 0;         // The ticks it asked to run.
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stands in for the free functions of control.h and moby_states.h, which carry no pointer
Requests g_requests;

}  // namespace

namespace openrac::program {

namespace control {

// Records the request.
void request() {
    g_requests.control = true;
}

// Whether it was requested.
bool requested() {
    return g_requests.control;
}

}  // namespace control

namespace moby_states {

// Records the request.
void request(const std::filesystem::path& out, long ticks) {
    g_requests.moby_states = out;
    g_requests.moby_states_ticks = ticks;
}

}  // namespace moby_states

}  // namespace openrac::program

namespace {

namespace fs = std::filesystem;
using openrac::program::Options;

// Parses `args` after the program's name.
Options parse(std::vector<std::string> args) {
    args.insert(args.begin(), "openrac-rac1-pal");
    std::vector<char*> argv;

    argv.reserve(args.size());

    // parse reads the arguments in place, as main hands them over.
    for (std::string& arg : args) {
        argv.push_back(arg.data());
    }

    return openrac::program::parse(static_cast<int>(argv.size()), argv.data());
}

// A fresh, empty folder under the temporary folder.
fs::path fresh_folder(const std::string& name) {
    const fs::path dir = fs::temp_directory_path() / ("openrac_program_options_" + name);

    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

// Writes `text` to `path`.
void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// Each option with a value sets its field, and each switch sets its flag.
void test_options_set_their_fields() {
    const Options o = parse(
        {"--data",
         "d",
         "--cards",
         "c",
         "--window",
         "--settings",
         "s.ini",
         "--controls",
         "k",
         "--plugins",
         "p.json",
         "--probes",
         "pr",
         "--levels",
         "l",
         "--frames",
         "12",
         "--skip-movies",
         "--unlock-all-weapons",
         "--unlock-all-gadgets",
         "--debug-dump",
         "dump",
         "--debug-overlay",
         "--asm-part",
         "part",
         "--interface-run",
         "run",
         "--interface-export",
         "out",
         "--interface-runs",
         "a",
         "--interface-runs",
         "b",
         "--only",
         "font",
         "--check-levels"}
    );
    CHECK(o.data == "d" && o.cards == "c" && o.window);
    CHECK(o.settings == "s.ini" && o.controls == "k" && o.plugins == "p.json" && o.probes == "pr");
    CHECK(o.levels == "l" && o.frames == 12 && o.skip_movies);
    CHECK(o.unlock_all_weapons && o.unlock_all_gadgets);
    CHECK(o.debug_dump == "dump" && o.debug_overlay && o.asm_part == "part");
    CHECK(o.interface_run == "run" && o.interface_export == "out" && o.interface_only == "font");
    CHECK(o.interface_runs == std::vector<fs::path>({"a", "b"}));
    CHECK(o.check_levels && o.keep_going && !o.no_mods && !o.expect_map);
}

// The options that set the game's C globals set them.
void test_options_set_the_games_globals() {
    openrac_game_no_card = 0;
    openrac_game_start_level = -1;
    parse({"--data", "d", "--no-card", "--level", "4"});
    CHECK(openrac_game_no_card == 1);
    CHECK(openrac_game_start_level == 4);
    openrac_game_start_level = -1;
}

// --stop-on-missing clears keep_going, and --keep-going after it sets it again.
void test_keep_going_is_the_last_one_named() {
    CHECK(!parse({"--data", "d", "--stop-on-missing"}).keep_going);
    CHECK(parse({"--data", "d", "--stop-on-missing", "--keep-going"}).keep_going);
}

// With no option for them, the folders come from --data and the data home.
void test_defaults_come_from_data_and_the_data_home() {
    const Options o = parse({"--data", "/x/active/rac1-pal/data"});

    CHECK(o.plugins == fs::path("/x/active/rac1-pal/data") / "plugins" / "plugins.json");
    CHECK(o.games_root == fs::path("/x/active"));
    CHECK(o.cards == openrac::program::data_home() / "memcard" / "SCES_509.16");
    CHECK(o.settings == openrac::program::data_home() / "settings" / "rac1-pal.ini");
    CHECK(o.controls == openrac::program::data_home() / "controls");
    CHECK(o.mod_data == openrac::program::data_home() / "mod-data");
    CHECK(o.frames == -1 && !o.window && !o.custom_map && o.destinations.empty());
}

// A number that does not parse throws out of parse rather than ending with the usage.
void test_a_bad_number_throws() {
    bool thrown = false;

    // stol throws on text that is not a number, and parse lets it out.
    try {
        parse({"--data", "d", "--frames", "many"});
    } catch (const std::invalid_argument&) {
        thrown = true;
    }

    CHECK(thrown);
}

// --control asks for the control and skips the movies; with --level it starts straight in it.
void test_control_skips_movies_and_starts_directly() {
    openrac_game_direct_start = 0;
    const Options o = parse({"--data", "d", "--level", "3", "--control"});

    CHECK(openrac::program::control::requested());
    CHECK(o.skip_movies);
    CHECK(openrac_game_direct_start == 1);
    openrac_game_start_level = -1;
    openrac_game_direct_start = 0;
}

// --moby-states asks for the states with its ticks, starts directly, and runs with an empty card
// folder and no native mods.
void test_moby_states_runs_without_the_players_files() {
    const Options o = parse(
        {"--data", "d", "--level", "2", "--moby-states", "states.json", "--moby-states-ticks", "40"}
    );
    const fs::path temp = fs::temp_directory_path() / "openrac-moby-states-card";

    CHECK(g_requests.moby_states == "states.json");
    CHECK(g_requests.moby_states_ticks == 40);
    CHECK(openrac_game_direct_start == 1 && o.skip_movies && o.no_mods);
    CHECK(o.cards == temp && fs::is_directory(temp));
    CHECK(o.plugins == temp / "no-plugins.json");
    openrac_game_start_level = -1;
    openrac_game_direct_start = 0;
}

// A map.json in --mods becomes the custom map; --no-mods clears --mods and reads none.
void test_a_map_pack_in_mods_is_read() {
    const fs::path mods = fresh_folder("map");

    write(
        mods / "map.json",
        R"({"format":1,"game":"rac1","version":"pal","id":"arena","name":"Arena","level":3,)"
        R"("spawn":[1,2,3]})"
    );
    const Options o = parse({"--data", "d", "--mods", mods.string(), "--map"});

    CHECK(o.custom_map && o.custom_map->id == "arena" && o.custom_map->level == 3);
    CHECK(o.expect_map);

    const Options off = parse({"--data", "d", "--mods", mods.string(), "--no-mods"});

    CHECK(off.no_mods && off.mods.empty() && !off.custom_map);
}

// A destinations.json in --mods is read when each destination's patches are there.
void test_destinations_in_mods_are_read() {
    const fs::path mods = fresh_folder("destinations");

    write(
        mods / "destinations.json",
        R"({"format":1,"game":"rac1","version":"pal","destinations":[{"format":1,"game":"rac1",)"
        R"("version":"pal","id":"harbor","name":"Harbor","level":2,"spawn":[1,2,3]}]})"
    );
    write(mods / "destinations" / "harbor" / "patches.tsv", "");
    const Options o = parse({"--data", "d", "--mods", mods.string(), "--destinations"});

    CHECK(o.destinations.size() == 1 && o.destinations[0].id == "harbor");
    CHECK(o.expect_destinations);
}

// The folder of all installed games is two up from a data folder under `active`, else none.
void test_games_root_of() {
    using openrac::program::games_root_of;
    CHECK(games_root_of("/g/active/rac1-pal/data") == fs::path("/g/active"));
    CHECK(games_root_of("/g/active/rac1-pal/data/") == fs::path("/g/active"));
    CHECK(games_root_of("/g/active/rac1-pal/other").empty());
    CHECK(games_root_of("/g/inactive/rac1-pal/data").empty());
}

// The program's name and version come from the game's id.
void test_program_name_and_version() {
    CHECK(openrac::program::program_name() == "openrac-rac1-pal");
    CHECK(openrac::program::game_version() == "pal");
    CHECK(openrac::program::default_levels("/d") == fs::path("/d") / "port" / "pal");
}

// The command line names the program by its own name and quotes an argument with a space, a
// quote or nothing in it, without escaping what is inside.
void test_command_line_quotes_but_does_not_escape() {
    std::vector<std::string> args = {"/bin/whatever", "--data", "a b", "", "x\"y", "it's"};
    std::vector<char*> argv;

    argv.reserve(args.size());

    // command_line reads them as main hands them over.
    for (std::string& arg : args) {
        argv.push_back(arg.data());
    }

    CHECK(
        openrac::program::command_line(static_cast<int>(argv.size()), argv.data())
        == R"(openrac-rac1-pal --data "a b" "" "x"y" "it's")"
    );
}

}  // namespace

// Runs the tests in order.
int main() {
    test_options_set_their_fields();
    test_options_set_the_games_globals();
    test_keep_going_is_the_last_one_named();
    test_defaults_come_from_data_and_the_data_home();
    test_a_bad_number_throws();
    test_control_skips_movies_and_starts_directly();
    test_moby_states_runs_without_the_players_files();
    test_a_map_pack_in_mods_is_read();
    test_destinations_in_mods_are_read();
    test_games_root_of();
    test_program_name_and_version();
    test_command_line_quotes_but_does_not_escape();

    return openrac::test::result();
}
