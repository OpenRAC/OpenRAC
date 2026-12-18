// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The places of the player's files (program/file_places.h): the folders made on first use, and the
// list the menu's Storage tab shows, read from the command line's paths.

#include "program/file_places.h"

#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "common/env.h"
#include "openrac/game_host.h"
#include "program/options.h"
#include "program/program.h"

namespace openrac::program {

namespace {

// `name` in the folder the player's own files go: OpenRAC's data folder, or on Android the app's
// own files (HOME, which the launcher sets; FilesProvider.kt shows its folders by name).
std::filesystem::path own_folder(const char* name) {
#if defined(__ANDROID__)
    std::filesystem::path dir = name;

    // With no HOME the folder is relative to the working folder.
    if (const std::optional<std::string> home = env::system_variable("HOME");
        home && !home->empty()) {
        dir = std::filesystem::path(*home) / name;
    }
#else
    const std::filesystem::path dir = data_home() / name;
#endif
    std::error_code ignored;

    std::filesystem::create_directories(dir, ignored);
    const std::filesystem::path absolute = std::filesystem::absolute(dir, ignored);

    // A path that cannot be made absolute is returned as it was built.
    return absolute.empty() ? dir : absolute;
}

}  // namespace

std::filesystem::path screenshots_dir() {
    return own_folder("screenshots");
}

std::filesystem::path recordings_dir() {
    return own_folder("perf");
}

std::vector<FilePlace> file_places() {
    const Options& o = g_options;
    std::vector<FilePlace> places;

    // This game's own, as the launcher's Storage tile lists them.
    places.push_back({"saves", "Saves", "This game's memory card.", o.cards});
    places.push_back(
        {"texture-packs",
         "Texture packs",
         "This game's texture packs.",
         o.data / "texture_packs" / openrac_game.id}
    );
    places.push_back({"mods", "Mods", "This game's mods, a folder each.", o.plugins.parent_path()});
    places.push_back(
        {.id = "exports",
         .title = "Exports",
         .help = "Models, textures and sounds you exported.",
         .folder = o.data / "exports",
         .when_used = true}
    );
    places.push_back(
        {.id = "overrides",
         .title = "Overrides",
         .help = "Replaced files the game reads over the disc's.",
         .folder = o.data / "overrides",
         .contributor = true}
    );
    places.push_back(
        {"logs",
         "Logs and crash reports",
         "The game's folder: a log each time you play, crash reports in crashes.",
         o.data}
    );
    // Shared by every game.
    places.push_back({"screenshots", "Screenshots", "Pictures you took.", screenshots_dir(), true});
    places.push_back(
        {.id = "settings",
         .title = "Settings",
         .help = "Each game's settings file.",
         .folder = o.settings.parent_path(),
         .shared = true,
         .contributor = true}
    );
    places.push_back(
        {.id = "controls",
         .title = "Controls",
         .help = "Your controls and shortcuts.",
         .folder = o.controls,
         .shared = true,
         .contributor = true}
    );
    places.push_back({"mod-files", "Mod files", "Each mod's own files.", o.mod_data, true});
    places.push_back(
        {.id = "recordings",
         .title = "Diagnostics recordings",
         .help = "Gameplay recordings and their reports.",
         .folder = recordings_dir(),
         .shared = true,
         .when_used = true}
    );
    // A folder the command line left out (a test's run): no row rather than one that opens the
    // working folder.
    std::erase_if(places, [](const FilePlace& p) { return p.folder.empty(); });

    // A relative --data or --cards: the full path, so the file manager opens the same folder.
    for (FilePlace& place : places) {
        std::error_code ignored;
        const std::filesystem::path absolute = std::filesystem::absolute(place.folder, ignored);

        // A path that cannot be made absolute stays as the command line gave it.
        if (!absolute.empty()) {
            place.folder = absolute.lexically_normal();
        }
    }

    return places;
}

}  // namespace openrac::program
