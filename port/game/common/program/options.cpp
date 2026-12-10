// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game program's command line and default paths (program/options.h): the parser, the usage
// it prints, and where a player's data lives when no option says (the folders the launcher uses).

#include "program/options.h"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "common/env.h"
#include "common/json.h"
#include "common/log.h"
#include "openrac/game_host.h"
#include "program/control.h"
#include "program/moby_states.h"

namespace openrac::program {
namespace {

// Logs `why` and the usage line, and ends the program with exit code 64 (EX_USAGE, the usage
// error of BSD's sysexits.h).
[[noreturn]] void usage(const std::string& why) {
    log::error("{}", why);
    log::error(
        "usage: {} --data <install>/active/{}/data [--cards DIR] [--frames N] [--stop-on-missing] "
        "[--level N] [--skip-movies] [--unlock-all-weapons] [--unlock-all-gadgets] "
        "[--mods DIR] [--map] [--ship-map] [--destinations] "
        "[--check-levels] [--interface-run FILE] "
        "[--interface-export DIR [--interface-runs FILE]... [--only font,interface,effects]] "
        "[--settings FILE] [--controls DIR] "
        "[--plugins FILE] [--probes DIR] [--no-mods] [--debug-overlay] [--debug-dump FILE] "
        "[--moby-states FILE [--moby-states-ticks N]] [--control]",
        program_name(),
        openrac_game.game
    );
    std::exit(64);
}

}  // namespace

// OpenRAC's folder in the player's data home, as the launcher finds it
// (launcher/core/src/saves.rs, data_home).
fs::path data_home() {
#if defined(__APPLE__)
    const std::optional<std::string> home = env::system_variable("HOME");
    fs::path base = fs::path(home.value_or(".")) / "Library/Application Support/OpenRAC";
#elif defined(_WIN32)
    // %LOCALAPPDATA%\openrac: the same folder whatever folder the game is started in.
    fs::path base;

    // The launcher's folder is under LOCALAPPDATA when Windows sets it.
    if (const std::optional<std::string> local = env::system_variable("LOCALAPPDATA");
        local && !local->empty()) {
        base = fs::path(*local) / "openrac";
    } else {
        // No LOCALAPPDATA (a stripped environment): the same folder under the user's profile.
        const std::optional<std::string> profile = env::system_variable("USERPROFILE");

        base = fs::path(profile.value_or(".")) / "AppData/Local/openrac";
    }
#else
    fs::path base;

    // XDG_DATA_HOME moves the data home when it is set, as the XDG base directory rules say.
    if (const std::optional<std::string> xdg = env::system_variable("XDG_DATA_HOME");
        xdg && !xdg->empty()) {
        base = fs::path(*xdg) / "openrac";
    } else {
        // Without it, the XDG default under HOME.
        const std::optional<std::string> home = env::system_variable("HOME");

        base = fs::path(home.value_or(".")) / ".local/share/openrac";
    }
#endif

    return base;
}

namespace {

#if defined(_WIN32)
// Moves the cards and settings of the folder Windows used before %LOCALAPPDATA% into `base`, the
// data home. That was the other systems' folder, HOME's .local/share/openrac, and with no HOME
// (the usual case there) the one under the folder the game was started in, which the launcher's
// Play does not keep the same. Copied without replacing what `base` has, then the old folder is
// renamed, so they come over once.
void move_old_data_home(const fs::path& base) {
    const std::optional<std::string> home = env::system_variable("HOME");
    const fs::path old = fs::path(home.value_or(".")) / ".local/share/openrac";
    std::error_code error;

    // Nothing to move: no old folder, or HOME points where the data home is.
    if (!fs::is_directory(old, error) || fs::equivalent(old, base, error)) {
        return;
    }

    fs::create_directories(base, error);
    fs::copy(old, base, fs::copy_options::recursive | fs::copy_options::skip_existing, error);

    // A copy that stopped part way leaves the old folder in place, to be tried at the next start.
    if (error) {
        log::warn(
            "the cards and settings in {} could not be copied to {}: {}",
            old.string(),
            base.string(),
            error.message()
        );
        return;
    }

    const fs::path moved = fs::path(old).concat(".moved");

    fs::rename(old, moved, error);

    // Kept under its name, the old folder is copied again next start, the new files left alone.
    if (error) {
        log::warn(
            "the cards and settings in {} are also in {}, but {} cannot be renamed {}: {}",
            old.string(),
            base.string(),
            old.string(),
            moved.filename().string(),
            error.message()
        );
        return;
    }

    log::info("the cards and settings in {} are now in {}", old.string(), base.string());
}
#endif

// Where the first memory card lives unless --cards says otherwise: the folder
// the launcher's save manager reads and backs up: <data home>/openrac/memcard/<serial>.
fs::path default_cards() {
    return data_home() / "memcard" / openrac_game.serial;
}

// The player's settings unless --settings says otherwise: <data home>/openrac/settings/<id>.ini.
fs::path default_settings() {
    return data_home() / "settings" / (std::string(openrac_game.id) + ".ini");
}

}  // namespace

std::string program_name() {
    return std::string("openrac-") + openrac_game.id;
}

std::string game_version() {
    const std::string id = openrac_game.id;
    const auto dash = id.find('-');

    // An id with no dash has no version part, so the whole id is used.
    return dash == std::string::npos ? id : id.substr(dash + 1);
}

fs::path levels_or_flat(const fs::path& own) {
    std::error_code ec;
    const fs::path flat = own.parent_path();

    // Only PAL had levels before each version got a folder, so only PAL looks for the old place.
    if (game_version() == "pal" && own.filename() == "pal"
        && !fs::exists(own / "level_99" / "manifest.json", ec)
        && fs::exists(flat / "level_99" / "manifest.json", ec)) {
        log::warn(
            "levels: reading the ones extracted before each version had a folder, in {} (extract "
            "again to "
            "move them into {})",
            flat.string(),
            own.string()
        );
        return flat;
    }

    return own;
}

fs::path games_root_of(const fs::path& data) {
    fs::path own = data.lexically_normal();

    // A path that ends in a separator names its folder by the part before it.
    if (!own.has_filename()) {
        own = own.parent_path();
    }

    // Only the launcher's layout, <install>/active/<game>/data, has a games folder to find.
    if (own.filename() != "data") {
        return {};
    }

    const fs::path active = own.parent_path().parent_path();

    // The folder two up is the games folder only when the launcher named it active.
    return active.filename() == "active" ? active : fs::path{};
}

fs::path default_levels(const fs::path& data) {
    return levels_or_flat(data / "port" / game_version());
}

Options parse(int argc, char** argv) {
    Options o;
    fs::path moby_states_out;
    // The ticks --moby-states runs when --moby-states-ticks does not say.
    long moby_states_ticks = 300;

    // Each argument is an option, and some take the next argument as their value.
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];

        // Takes the option's value, the next argument; a missing one stops the program.
        auto value = [&]() -> std::string {
            // The option is the last argument, so its value is missing.
            if (i + 1 >= argc) {
                usage("missing value for " + a);
            }

            return argv[++i];
        };

        // Each option sets its field of `o` or a game_host.h global (options.h says what for).
        if (a == "--data") {
            o.data = value();
        } else if (a == "--cards") {
            o.cards = value();
        } else if (a == "--no-card") {
            openrac_game_no_card = 1;
        } else if (a == "--window") {
            o.window = true;
        } else if (a == "--mods") {
            o.mods = value();
        } else if (a == "--map") {
            o.expect_map = true;
        } else if (a == "--settings") {
            o.settings = value();
        } else if (a == "--controls") {
            o.controls = value();
        } else if (a == "--plugins") {
            o.plugins = value();
        } else if (a == "--probes") {
            o.probes = value();
        } else if (a == "--no-mods") {
            o.no_mods = true;
        } else if (a == "--levels") {
            o.levels = value();
        } else if (a == "--frames") {
            o.frames = std::stol(value());
        } else if (a == "--level") {
            openrac_game_start_level = std::stoi(value());
        } else if (a == "--moby-states") {
            moby_states_out = value();
        } else if (a == "--moby-states-ticks") {
            moby_states_ticks = std::stol(value());
        } else if (a == "--control") {
            control::request();
        } else if (a == "--skip-movies") {
            o.skip_movies = true;
        } else if (a == "--unlock-all-weapons") {
            o.unlock_all_weapons = true;
        } else if (a == "--unlock-all-gadgets") {
            o.unlock_all_gadgets = true;
        } else if (a == "--keep-going") {
            o.keep_going = true;
        } else if (a == "--stop-on-missing") {
            o.keep_going = false;
        } else if (a == "--debug-dump") {
            o.debug_dump = value();
        } else if (a == "--debug-overlay") {
            o.debug_overlay = true;
        } else if (a == "--ship-map") {
            o.ship_map = true;
        } else if (a == "--destinations") {
            o.expect_destinations = true;
        } else if (a == "--asm-part") {
            o.asm_part = value();
        } else if (a == "--interface-run") {
            o.interface_run = value();
        } else if (a == "--interface-export") {
            o.interface_export = value();

            // An empty folder would start the game instead of exporting.
            if (o.interface_export.empty()) {
                usage("--interface-export needs a folder");
            }
        } else if (a == "--interface-runs") {
            o.interface_runs.emplace_back(value());
        } else if (a == "--only") {
            o.interface_only = value();
        } else if (a == "--check-levels") {
            o.check_levels = true;
        } else if (a == "--help" || a == "-h") {
            usage(program_name() + ": " + openrac_game.title + ", native");
        } else {
            // Anything else is a typo or another build's option; the usage lists what there is.
            usage("unknown option " + a);
        }
    }

    // --control (control.h): driven over stdin and stdout, without movies. tools/game_mcp.py also
    // sets OPENRAC_DIRECT, which skips the title's notices (rac1/host/boot.c).
    if (control::requested()) {
        // With --level, the driven game starts directly in that level (openrac_game_direct_start).
        if (openrac_game_start_level >= 0) {
            openrac_game_direct_start = 1;
        }

        o.skip_movies = true;
    }

    // --moby-states FILE (moby_states.h): straight into the --level, no movies, no card of the
    // player's (an empty one in the temporary folder, which the game finds blank and asks nothing
    // of), none of the player's native mods (a mod list that is not there), and no mods folder but
    // the packed levels --mods names (OpenRAC Editor's openrac/tools/moby_states.py after_pack).
    if (!moby_states_out.empty()) {
        // The moby states are read in one level, so the run needs one.
        if (openrac_game_start_level < 0) {
            usage("--moby-states needs --level");
        }

        moby_states::request(moby_states_out, moby_states_ticks);
        openrac_game_direct_start = 1;
        o.skip_movies = true;
        o.no_mods = o.no_mods || o.mods.empty();
        std::error_code e;
        const fs::path temp = fs::temp_directory_path(e) / "openrac-moby-states-card";

        // An empty card folder of its own keeps the player's cards out of the run.
        if (o.cards.empty()) {
            o.cards = temp;
            fs::create_directories(o.cards, e);
        }

        o.plugins = temp / "no-plugins.json";
    }

    // No --data: the launcher's OPENRAC_DATA is the last place to look.
    if (o.data.empty()) {
        // The variable is set, so its folder is the data folder.
        if (const std::optional<std::string_view> data = env::value(env::Var::Data)) {
            o.data = *data;
        } else {
            // Nothing names a data folder, so there is nothing to run.
            usage(
                std::string("no data folder: pass --data, the folder the extractor wrote for ")
                + openrac_game.game
            );
        }
    }

#if defined(_WIN32)
    // The defaults below are in the data home: what an older build kept elsewhere comes over first.
    if (o.cards.empty() || o.settings.empty()) {
        move_old_data_home(data_home());
    }

#endif
    // The cards default to the folder the launcher's save manager reads.
    if (o.cards.empty()) {
        o.cards = default_cards();
    }

    // The settings file is per game version, in the data home too.
    if (o.settings.empty()) {
        o.settings = default_settings();
    }

    // The controls are the player's, not a version's: every version of a game reads the same
    // folder (controls_store.h).
    if (o.controls.empty()) {
        o.controls = data_home() / "controls";
    }

    // The mods' own files, a folder per mod's id, beside the cards (openrac_api.data_dir).
    if (o.mod_data.empty()) {
        o.mod_data = data_home() / "mod-data";
    }

    // The installed games' folders (interface 1.33): the launcher's layout beside --data, or
    // OPENRAC_GAMES_ROOT (tests and development).
    if (o.games_root.empty()) {
        const std::optional<std::string_view> root = env::value(env::Var::GamesRoot);

        o.games_root = root ? fs::path(std::string(*root)) : games_root_of(o.data);
    }

    // The mods' list sits in the data folder unless --plugins names one.
    if (o.plugins.empty()) {
        o.plugins = o.data / "plugins" / "plugins.json";
    }

    // Purist mode drops the mods folder; otherwise a map pack in it is read now.
    if (o.no_mods) {
        o.mods.clear();
    } else if (!o.mods.empty() && fs::exists(o.mods / "map.json")) {
        const fs::path path = o.mods / "map.json";
        std::ifstream file(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), {});
        CustomMap map;
        std::string error;

        // A map.json that cannot be read or checked stops the program before any mod data is used.
        if (!file || !parse_custom_map(text, openrac_game.game, game_version(), map, error)) {
            usage(path.string() + ": " + (error.empty() ? "cannot be read" : error));
        }

        o.custom_map = std::move(map);
    }

    // The launcher's --map asks for a map pack, so a run without one stops here.
    if (o.expect_map && !o.custom_map) {
        usage("--map requires an active map pack in --mods (with mods enabled)");
    }

    // With mods on, a destinations registry in the mods folder is read and checked.
    if (!o.no_mods && !o.mods.empty() && fs::exists(o.mods / "destinations.json")) {
        // A standalone map and ship destinations cannot share one mods folder.
        if (o.custom_map) {
            usage("Standalone maps cannot be mixed with ship destinations");
        }

        std::ifstream file(o.mods / "destinations.json", std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), {});
        std::string error;

        // A registry that cannot be read or checked stops the program.
        if (!file
            || !parse_destinations(
                text, openrac_game.game, game_version(), o.destinations, error
            )) {
            usage(error.empty() ? "Cannot read destinations.json" : error);
        }

        // Each destination needs its prepared mount, or its files would come from the disc.
        for (const auto& map : o.destinations) {
            // A destination is ready when its prepared mount has its patches.tsv.
            if (!fs::is_regular_file(o.mods / "destinations" / map.id / "patches.tsv")) {
                usage("Destination mount is missing: " + map.id + "; prepare the mods again");
            }
        }
    }

    // The launcher's --destinations asks for prepared destinations; a run without them stops.
    if (o.expect_destinations && o.destinations.empty()) {
        usage("--destinations requires prepared destination packs with mods enabled");
    }

    // The ship map is a rac1 feature and needs the map pack it flies to.
    if (o.ship_map && (!o.custom_map || std::string_view(openrac_game.game) != "rac1")) {
        usage("--ship-map requires a Ratchet & Clank map pack in --mods");
    }

    // The ship map's stack must hold the selected map pack and nothing else.
    if (o.ship_map) {
        json::Value stack;
        std::string error;

        // A stack.json that cannot be read, or holds more than that one layer, stops the program.
        if (!json::parse_file((o.mods / "stack.json").string(), stack, error)
            || !stack["layers"].is_array() || stack["layers"].items().size() != 1
            || stack["layers"].items()[0]["id"].string() != o.custom_map->id) {
            usage("--ship-map needs a separate stack containing only the selected map pack");
        }
    }

    return o;
}

std::string command_line(int argc, char** argv) {
    std::string line;

    // Every argument goes on the line in the order it was typed.
    for (int i = 0; i < argc; ++i) {
        // The first word is the program's name rather than the path it was started by.
        std::string a = i == 0 ? program_name() : std::string(argv[i]);

        // An empty argument or one with a space or a quote is quoted, so the line can be read back.
        if (a.find_first_of(" \"'") != std::string::npos || a.empty()) {
            a = "\"" + a + "\"";
        }

        line += (i == 0 ? "" : " ") + a;
    }

    return line;
}

}  // namespace openrac::program
