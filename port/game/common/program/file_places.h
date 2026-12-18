// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The folders OpenRAC writes the player's files to, in one list: the menu's Storage tab shows
// them, and nothing else in the game opens a folder. The launcher's Storage tile lists the same
// places (launcher/core/src/files.rs).

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace openrac::program {

// One folder of the player's files, as the menu's Storage tab shows it.
struct FilePlace {
    std::string id;                // "screenshots"
    std::string title;             // "Screenshots"
    std::string help;              // one line on what is in it
    std::filesystem::path folder;  // The folder itself, absolute when it can be made so.
    bool shared = false;           // Every game's, not this game's alone.
    bool contributor = false;      // Only a contributor opens it: shown with the developer tools.
    bool when_used = false;        // Shown once it holds a file.
};

// The places of the running game, in the order the menu shows them: this game's, then the
// ones every game shares. The launcher's Storage tile hides the same ones (StorageBlock.svelte).
std::vector<FilePlace> file_places();

// Where screenshots go: screenshots/ in OpenRAC's data folder (on Android the app's own files,
// which the Files app shows as "Screenshots"). Made if missing.
std::filesystem::path screenshots_dir();

// Where diagnostics recordings go: perf/ beside the screenshots. Made if missing.
std::filesystem::path recordings_dir();

// The line a notification adds under a saved file: where the player finds it.
inline constexpr const char* kFilesHint = "Find it in the menu, under Storage";

}  // namespace openrac::program
