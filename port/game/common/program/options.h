// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game program's command line and the paths it reads by default: what each option sets
// (Options), the folders the launcher keeps a player's cards, settings and levels in, and the
// command line as the session's log shows it. main.cpp parses the command line once, before
// anything else, into program.h's g_options.

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "custom_map.h"

namespace openrac::program {

namespace fs = std::filesystem;

// What the command line asked for, with the defaults parse fills in.
struct Options {
    fs::path data;           // The data folder the extractor wrote (--data, or OPENRAC_DATA).
    fs::path cards;          // The memory card folder (--cards, or the launcher's memcard folder).
    long frames = -1;        // The frames to run before the program ends; -1 runs on (--frames).
    bool keep_going = true;  // False stops at the first function without C (--stop-on-missing).
    bool window = false;     // True when the game is shown in a window (--window).
    bool skip_movies = false;         // development probes; not movie-playback validation
    bool unlock_all_weapons = false;  // True gives the hero every weapon (program/tools.cpp).
    bool unlock_all_gadgets = false;  // True gives the hero every gadget (program/tools.cpp).

    fs::path levels;  // the extracted levels the window draws (level_00, ...)

    // levels edited in OpenRAC Editor and packed (OpenRAC Editor's openrac/tools/pack.py), read in
    // place of the disc's
    fs::path mods;

    fs::path settings;  // the player's settings (settings.h); in OpenRAC's data folder unless given
    fs::path controls;  // the player's controls files (controls_store.h); likewise
    fs::path mod_data;  // the native mods' own folders (openrac_api.data_dir); likewise
    fs::path games_root;  // the installed games' folders (openrac_api.game_data_dir); games_root_of
    fs::path plugins;  // the native mods' list (mods.h): <data>/plugins/plugins.json unless given
    fs::path probes;   // the player's probe bakes, a level_NN folder each (enhanced rendering)
    bool no_mods = false;     // purist mode: no native mod is loaded (docs/port/MODS.md)
    bool expect_map = false;  // --map: the launcher requires map support, including on older builds

    bool ship_map = false;  // opt-in PAL/NTSC ship destination, with campaign cards disabled
    bool expect_destinations = false;     // requires the new registry on older launchers/builds
    std::vector<CustomMap> destinations;  // installed worlds, each with its own private mount
    std::optional<CustomMap> custom_map;  // map.json of the stacked packs, only with mods on

    // each frame's measurements, a JSON object a line (docs/port/DEBUGGING.md)
    fs::path debug_dump;

    bool debug_overlay = false;  // the debug overlay shown from the start (F3 shows and hides it)

    // read every extracted level as the window would, say what is wrong, and stop
    bool check_levels = false;

    // --interface-run: note the interface textures, write a run file at exit
    fs::path interface_run;

    fs::path interface_export;  // --interface-export: rebuild the run files' textures here, and end
    std::vector<fs::path> interface_runs;  // --interface-runs (repeatable): the run files to export
    std::string interface_only;  // --only: the categories to export ("font,interface,effects")

    // the part of the game built from the disc (program/asm_part.cpp), if not
    // in its place in the data folder
    fs::path asm_part;
};

// OpenRAC's folder in the player's data home, where the launcher keeps cards and settings:
// %LOCALAPPDATA%\openrac on Windows (launcher/core/src/saves.rs, data_home).
fs::path data_home();

// The folder the installed games sit in (interface 1.33): the launcher's <install>/active, beside this
// game's data folder (<install>/active/<game>/data). Empty when `data` is not laid out so.
fs::path games_root_of(const fs::path& data);

// Returns this program's name, openrac-<id> (openrac-rac1-pal).
std::string program_name();

// This program's version: "rac1-pal" -> pal.
std::string game_version();

// Each version's levels sit in a folder of their own (<data>/port/<version>, the checkout's
// assets/port/<game>/<version>). PAL's levels extracted before that layout sit straight in the
// folder above (the only version that had them) and are read there until extracted again, whether
// the folder came from --levels or the default.
fs::path levels_or_flat(const fs::path& own);

// Where the levels are without --levels.
fs::path default_levels(const fs::path& data);

// Reads the command line into Options, with the defaults where an option is not given. Prints the
// usage and ends the program (exit code 64) on an unknown option, a missing value, or no data
// folder. --no-card and --level set game_host.h's openrac_game_no_card and
// openrac_game_start_level.
Options parse(int argc, char** argv);

// The command line as it was typed, quoted where needed, with the home folder as ~.
std::string command_line(int argc, char** argv);

}  // namespace openrac::program
