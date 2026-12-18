// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's Storage tab: a row for each folder OpenRAC keeps the player's files in
// (program/file_places.h), this game's first and then the ones every game shares, with the
// launcher's colour for it and how many files it holds. A press opens the folder in the system's
// file manager (the Files app on Android); when nothing can open it, its path is copied instead
// and a notification says where it is. This is the only place in the game that opens a folder.
// Nothing is removed here: the game is running, and the launcher removes nothing meanwhile either.

#include <chrono>
#include <filesystem>
#include <format>
#include <imgui.h>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <SDL3/SDL.h>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "platform/show_folder.h"
#include "program/file_places.h"

namespace openrac::frontend::debug_overlay {

namespace {

// One row of the Storage tab: the place, its path as text and how many files it holds.
struct FileRow {
    program::FilePlace place;  // The folder, its title and its help text.
    std::string path;          // UTF-8, whatever the player's name
    std::string count;         // "12 files", "Empty"
    bool empty = false;        // It holds no file.
};

// A place's colour, as the launcher's Storage tile has it (StorageBlock.svelte COLORS).
struct PlaceColor {
    std::string_view id;  // FilePlace::id
    ImU32 color;          // the square before the row's name
};

constexpr PlaceColor kColors[] = {
    {.id = "saves", .color = IM_COL32(0xd9, 0xa0, 0x5b, 0xff)},
    {.id = "texture-packs", .color = IM_COL32(0xb9, 0x71, 0x6b, 0xff)},
    {.id = "overrides", .color = IM_COL32(0xb9, 0x71, 0x6b, 0xff)},
    {.id = "mods", .color = IM_COL32(0x9c, 0x82, 0xb5, 0xff)},
    {.id = "mod-files", .color = IM_COL32(0x9c, 0x82, 0xb5, 0xff)},
    {.id = "exports", .color = IM_COL32(0xa5, 0x9a, 0x7f, 0xff)},
    {.id = "logs", .color = IM_COL32(0x7d, 0x74, 0x68, 0xff)},
    {.id = "screenshots", .color = IM_COL32(0x6f, 0x9c, 0x97, 0xff)},
    {.id = "settings", .color = IM_COL32(0x8e, 0x76, 0x55, 0xff)},
    {.id = "controls", .color = IM_COL32(0xc9, 0x8a, 0x4b, 0xff)},
    {.id = "recordings", .color = IM_COL32(0x7d, 0x94, 0x66, 0xff)},
};

// Returns the colour of the place `id`; a place with none gets the launcher's grey.
ImU32 color_of(std::string_view id) {
    // The first entry with this id.
    for (const PlaceColor& c : kColors) {
        if (c.id == id) {
            return c.color;
        }
    }

    return IM_COL32(0x5d, 0x58, 0x52, 0xff);
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the Storage tab's free functions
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

        row.empty = row.count == "Empty";

        // As the launcher: a contributor's folder shows with the developer tools only, and one
        // the player rarely fills shows once it holds a file.
        if ((place.contributor || (place.when_used && row.empty)) && !s.developer) {
            continue;
        }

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

    bool shared = false;  // The shared places' heading is drawn.

    // One row a place, its file count drawn at the right, centred on the row's middle.
    for (const FileRow& row : g_rows) {
        // The first shared place starts their group, as in the launcher's Storage tile.
        if (row.place.shared && !shared) {
            shared = true;
            menu_heading("Shared by all games");
        }

        // The launcher's square before the name: filled, or a ring for a folder with no file.
        const RowExtra extra{
            .icon = [&row](ImDrawList* list, ImVec2 a, float size) {
                const float side = size * 0.5f;
                const ImVec2 from(a.x + (size - side) * 0.5f, a.y + (size - side) * 0.5f);
                const ImVec2 to(from.x + side, from.y + side);
                const ImU32 color = color_of(row.place.id);

                // An empty folder: the colour as a ring, as in the launcher.
                if (row.empty) {
                    list->AddRect(from, to, color, side * 0.25f, 0, side * 0.17f);
                } else {
                    list->AddRectFilled(from, to, color, side * 0.25f);
                }
            },
        };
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
            row.place.id.c_str(),
            &extra
        );
        note_hover_row(entry, section, row.place.title, row.place.help + "\n\n" + row.path);

        // A press opens the folder.
        if (pressed) {
            open(row);
        }
    }
}

}  // namespace openrac::frontend::debug_overlay
