// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's Files tab: a row for each folder OpenRAC keeps the player's files in
// (program/file_places.h), with how many files it holds. A press opens the folder in the system's
// file manager (the Files app on Android); when nothing can open it, its path is copied instead
// and a notification says where it is. This is the only place in the game that opens a folder.

#include <chrono>
#include <filesystem>
#include <format>
#include <imgui.h>
#include <string>
#include <system_error>
#include <vector>

#include <SDL3/SDL.h>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "platform/show_folder.h"
#include "program/file_places.h"

namespace openrac::frontend::debug_overlay {

namespace {

// One row of the Files tab: the place, its path as text and how many files it holds.
struct FileRow {
    program::FilePlace place;  // The folder, its title and its help text.
    std::string path;          // UTF-8, whatever the player's name
    std::string count;         // "12 files", "Empty"
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the Files tab's free functions
// carry no state pointer; only the window thread touches these (11.4)

// The rows the tab shows, read again by refresh().
std::vector<FileRow> g_rows;

// The rows are read on the first frame: -10 s is long before any ImGui time.
double g_read_at = -10.0;  // ImGui's time the rows were last read

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns `path` as UTF-8 text.
std::string utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();

    return std::string(text.begin(), text.end());
}

// Returns how many files `folder` holds, as the row shows it: "Empty", "1 file", up to "1000+ files".
std::string count_of(const std::filesystem::path& folder) {
    std::error_code e;
    int files = 0;

    // Counting stops at the end of the folder or at a read error, which leaves the count so far.
    for (std::filesystem::directory_iterator it(folder, e), end; !e && it != end; it.increment(e)) {
        ++files;

        // Past 999 the row says "1000+", so the rest of a big folder is not read.
        if (files > 999) {
            break;
        }
    }

    // A folder that is missing or cannot be read shows as empty too.
    if (files == 0) {
        return "Empty";
    }

    // Past the limit the row gives no exact number; one file is a singular.
    return files > 999 ? std::string("1000+ files")
                       : std::format("{} {}", files, files == 1 ? "file" : "files");
}

// The places again, at most once a second: a screenshot taken meanwhile shows in its count.
void refresh() {
    const double now = ImGui::GetTime();

    // Rows read less than a second ago are fresh enough.
    if (now - g_read_at < 1.0 && !g_rows.empty()) {
        return;
    }

    g_read_at = now;
    g_rows.clear();

    // One row a place, in the order file_places() gives them.
    for (program::FilePlace& place : program::file_places()) {
        FileRow row{.place = {}, .path = utf8(place.folder), .count = count_of(place.folder)};

        row.place = std::move(place);
        g_rows.push_back(std::move(row));
    }
}

// Opens the row's folder in the file manager, made first if it is missing; else copies its path and
// says so.
void open(const FileRow& row) {
    std::error_code ignored;

    std::filesystem::create_directories(row.place.folder, ignored);

    // The file manager has it, so no notification is needed.
    if (platform::show_folder(row.place.folder)) {
        return;
    }

    // Nothing could open it: the path goes to the clipboard and a warning stays up 8 seconds.
    const bool copied = SDL_SetClipboardText(row.path.c_str());

    notify({
        .id = "files.open",
        .title = "This folder cannot be opened here",
        .text = row.path,
        .where = copied ? "Its path is copied" : std::string(),
        .tone = Tone::Warning,
        .seconds = 8.0,
    });
}

}  // namespace

void file_places_panel() {
    refresh();
    const int entry = static_cast<int>(menu::Id::FilePlaces);
    const char* section = menu::entry(menu::Id::FilePlaces).section;

    // One row a place, its file count drawn at the right, centred on the row's middle.
    for (const FileRow& row : g_rows) {
        const bool pressed = menu_row(
            row.place.title.c_str(),
            ui().text,
            [&](ImDrawList* list, ImVec2 right) {
                const ImVec2 size = ImGui::CalcTextSize(row.count.c_str());
                list->AddText(
                    ImVec2(right.x - size.x, right.y - size.y * 0.5f), ui().dim, row.count.c_str()
                );
            },
            0.0f,
            row.place.id.c_str()
        );
        note_hover_row(entry, section, row.place.title, row.place.help + "\n\n" + row.path);

        // A press opens the folder.
        if (pressed) {
            open(row);
        }
    }
}

}  // namespace openrac::frontend::debug_overlay
