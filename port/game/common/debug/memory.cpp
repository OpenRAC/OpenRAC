// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's memory section and its memory viewer: the host's memory, a map of the game's
// main memory and the bytes at an address (debug/overlay.h).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <imgui.h>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "debug/overlay.h"
#include "openrac/guest.h"
#include "renderer/gl/gl_stats.h"

namespace openrac::frontend::debug_overlay {

void scan_ram() {
    // No game memory yet, or already scanned in this group of 25 ticks (about twice a second).
    if (s.ram.size() < kCellBytes || s.scanned_at == s.tick / 25) {
        return;
    }

    // The first scan has nothing to compare with, so no cell counts as changed.
    const bool first = s.scanned_at == ~0ull;

    s.scanned_at = s.tick / 25;
    s.used_pages = 0;
    const std::size_t cells = s.ram.size() / kCellBytes;

    s.cells.resize(cells);

    // Each cell: how many of its pages hold any data, and a hash of its bytes.
    for (std::size_t cell = 0; cell < cells; ++cell) {
        std::uint16_t used = 0;
        std::uint64_t sum = 0;
        const std::uint8_t* base = s.ram.data() + cell * kCellBytes;

        // Pages of 4096 bytes; a page with a byte that is not zero is in use.
        for (std::uint32_t page = 0; page < kCellBytes / 4096; ++page) {
            std::uint64_t any = 0;

            // Eight bytes at a time, OR-ed to find data and hashed with 31 to see a change.
            for (std::uint32_t i = 0; i < 4096; i += 8) {
                std::uint64_t word = 0;

                std::memcpy(&word, base + static_cast<std::size_t>(page) * 4096 + i, 8);
                any |= word;
                sum = sum * 31 + word;
            }

            used = static_cast<std::uint16_t>(used + (any != 0 ? 1 : 0));
        }

        s.cells[cell].changed = !first && sum != s.cells[cell].sum;
        s.cells[cell].sum = sum;
        s.cells[cell].used_pages = used;
        s.used_pages += used;
    }
}

namespace {

// Returns a cell's colour in the map: empty is dark grey, changing is orange, the rest green, as
// bright as `level`.
ImU32 cell_colour(const RamCell& c, int level) {
    // Empty is dark grey.
    if (c.used_pages == 0) {
        return IM_COL32(40, 40, 48, 255);
    }

    // Changing is orange.
    if (c.changed) {
        return IM_COL32(level, level * 6 / 10, 30, 255);
    }

    return IM_COL32(40, level, 70, 255);
}

// Draws the map of game memory, one cell of 128 KB a rectangle; hovering a cell names its
// addresses and a click opens it in the viewer.
void ram_map() {
    // The map: 128 KB a cell, 64 a row (8 MB); brighter with more of it in use, orange where it
    // changed since the last look (twice a second).
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    // A cell is 5 by 9 unscaled pixels.
    const float cw = dp(5.0f);
    const float ch = dp(9.0f);
    ImDrawList* draw = ImGui::GetWindowDrawList();

    const std::size_t cells = s.cells.size();
    const std::size_t rows = (cells + 63) / 64;

    // One rectangle a cell, 64 to a row.
    for (std::size_t cell = 0; cell < cells; ++cell) {
        const float x = origin.x + static_cast<float>(cell % 64) * cw;
        const std::size_t row = cell / 64;
        const float y = origin.y + static_cast<float>(row) * ch;
        const RamCell& c = s.cells[cell];
        // Brightness from 70 for one page to 255 for all 32 pages of the cell.
        const int level = c.used_pages == 0 ? 0 : 70 + c.used_pages * 185 / 32;

        draw->AddRectFilled(
            ImVec2(x, y), ImVec2(x + cw - 1.0f, y + ch - 1.0f), cell_colour(c, level)
        );
    }

    // An invisible button over the map takes its hover and click.
    ImGui::InvisibleButton("ram map", ImVec2(64.0f * cw, static_cast<float>(rows) * ch));

    // Hovering a cell names its addresses; a click opens it in the viewer.
    if (cells != 0 && ImGui::IsItemHovered()) {
        const ImVec2 mouse = ImGui::GetMousePos();

        // The column and row under the mouse, held inside the map's 64 columns and its rows.
        const std::size_t column =
            static_cast<std::size_t>(std::clamp((mouse.x - origin.x) / cw, 0.0f, 63.0f));
        const std::size_t line = static_cast<std::size_t>(
            std::clamp((mouse.y - origin.y) / ch, 0.0f, static_cast<float>(rows - 1))
        );
        const std::size_t cell = line * 64 + column;

        ImGui::SetTooltip(
            "%#010x - %#010x: %d of 32 pages in use%s\nclick: open in the memory viewer",
            static_cast<unsigned>(cell * kCellBytes),
            static_cast<unsigned>((cell + 1) * kCellBytes - 1),
            static_cast<int>(s.cells[cell].used_pages),
            s.cells[cell].changed ? ", changing" : ""
        );

        // A click opens the viewer at the cell's first byte.
        if (ImGui::IsItemClicked()) {
            s.view_address = static_cast<std::uint32_t>(cell * kCellBytes);
            s.memory_viewer = true;
        }
    }
}

// Writes the game's main memory to ram_<tick>.bin in the working folder, and says so in the
// overlay's message line.
void write_ram_file() {
    const std::string path = std::format("ram_{}.bin", s.tick);

    // A file that cannot be opened is reported in the overlay's message line.
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closed two lines down
    if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(s.ram.data(), 1, s.ram.size(), f);
        std::fclose(f);  // NOLINT(cppcoreguidelines-owning-memory): opened above
        s.message = "main memory written to " + path;
        log::info("{}", s.message);
    } else {
        s.message = "cannot write " + path;
    }
}

// Keeps the memory viewer in the bottom right corner of the screen, partly see-through.
void place_memory_viewer() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    // Kept in the bottom right corner, whatever its size becomes.
    // It sits 10 unscaled pixels in, and its background is 88 percent opaque.
    ImGui::SetNextWindowPos(
        ImVec2(
            viewport->WorkPos.x + viewport->WorkSize.x - 10.0f,
            viewport->WorkPos.y + viewport->WorkSize.y - 10.0f
        ),
        ImGuiCond_Always,
        ImVec2(1.0f, 1.0f)
    );
    ImGui::SetNextWindowBgAlpha(0.88f);
}

// Draws the viewer's address box and its buttons, which move the view.
void viewer_controls() {
    // The address typed in, in hexadecimal, kept between frames; it starts at 0x100000.
    static char input[16] = "100000";

    ImGui::SetNextItemWidth(dp(90.0f));

    // Enter moves the viewer to the address typed.
    if (ImGui::InputText(
            "address",
            input,
            sizeof(input),
            ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue
        )) {
        s.view_address = static_cast<std::uint32_t>(std::strtoul(input, nullptr, 16));
    }

    // Moves the viewer to `address`, masked to main memory on 16 bytes, and shows it typed.
    const auto go = [&](std::uint32_t address) {
        s.view_address = address & 0x01FFFFF0;
        std::snprintf(input, sizeof(input), "%X", static_cast<unsigned>(s.view_address));
    };
    ImGui::SameLine();

    // Back one page of the view: 0x100 bytes, its 16 lines of 16.
    if (ImGui::Button("-0x100")) {
        go(s.view_address - 0x100);
    }

    ImGui::SameLine();

    // On one page of the view.
    if (ImGui::Button("+0x100")) {
        go(s.view_address + 0x100);
    }

    ImGui::SameLine();

    // Reads the word at the view as a pointer and goes there.
    if (ImGui::Button("follow")) {
        go(read<std::uint32_t>(s.view_address));
    }

    ImGui::SameLine();
    ImGui::Checkbox("words", &s.view_words);

    // A button for the selected moby's record, while one is selected.
    if (s.selected != 0) {
        ImGui::SameLine();

        // Goes to the moby's record.
        if (ImGui::Button("selected moby")) {
            go(s.selected);
        }
    }
}

// Returns the view's line of 16 bytes at `at`: as four words and their floats, or as bytes and
// their text.
std::string view_line(std::uint32_t at) {
    std::string out = std::format("{:08X} ", at);

    // As words: four words in hexadecimal, then the same as floats.
    if (s.view_words) {
        // The line's four words.
        for (std::uint32_t i = 0; i < 16; i += 4) {
            out += std::format(" {:08X}", read<std::uint32_t>(at + i));
        }

        out += "  ";

        // The same words as floats.
        for (std::uint32_t i = 0; i < 16; i += 4) {
            const float f = read<float>(at + i);

            // A float outside 1e-4 to 1e7 is likely not a float, so it shows a dot.
            out +=
                std::isfinite(f) && std::fabs(f) < 1.0e7f && (std::fabs(f) > 1.0e-4f || f == 0.0f)
                    ? std::format(" {:10.3f}", f)
                    : std::string("          .");
        }
    } else {
        // As bytes: sixteen in hexadecimal, then as text.
        for (std::uint32_t i = 0; i < 16; ++i) {
            out += std::format(" {:02X}", read<std::uint8_t>(at + i));
        }

        out += "  ";

        // The same bytes as text.
        for (std::uint32_t i = 0; i < 16; ++i) {
            const char c = static_cast<char>(read<std::uint8_t>(at + i));

            // Printable ASCII (space to tilde) shows as itself, the rest as a dot.
            out += c >= 0x20 && c < 0x7F ? c : '.';
        }
    }

    return out;
}

}  // namespace

void memory_section() {
    const stats::ProcessMemory host = stats::process_memory();

    // The footprint and the peak are left out on a system that does not give them (0).
    text(
        "host process: {} resident{}{}",
        megabytes(host.resident),
        host.footprint != 0 ? std::format(", {} footprint", megabytes(host.footprint))
                            : std::string(),
        host.peak != 0 ? std::format(", peak {}", megabytes(host.peak)) : std::string()
    );
    const renderer::gl_stats::Textures textures = renderer::gl_stats::textures();

    text("GL textures: {} in {} textures", megabytes(textures.bytes), textures.count);
    scan_ram();
    text(
        "game memory: {} MB, {} holding data ({} of {} pages)",
        // Bytes to MB with the shift of 20; pages are 4096 bytes.
        static_cast<unsigned>(s.ram.size() >> 20),
        megabytes(static_cast<std::uint64_t>(s.used_pages) * 4096),
        s.used_pages,
        static_cast<unsigned>(s.ram.size() / 4096)
    );
    text_coloured(kDim, "the game's own heaps are not read yet: their headers are not identified");
    // The stack grows down from its top; 1024 bytes a KB.
    text(
        "game stack: {:.1f} KB in use of 1024",
        static_cast<double>(GUEST_STACK_TOP - openrac_guest_sp) / 1024.0
    );
    ram_map();

    text_coloured(kDim, "0 MB at the top left, 8 MB a row; orange: changing");
    ImGui::Checkbox("memory viewer", &s.memory_viewer);
    ImGui::SameLine();

    // Writes the game's main memory to ram_<tick>.bin in the working folder.
    if (ImGui::Button("write memory to a file")) {
        write_ram_file();
    }
}

void memory_viewer_window() {
    // The viewer is shut: nothing to draw.
    if (!s.memory_viewer) {
        return;
    }

    place_memory_viewer();

    // The window can be shut from its own title bar, which clears s.memory_viewer.
    if (ImGui::Begin(
            "Game memory",
            &s.memory_viewer,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoSavedSettings
        )) {
        viewer_controls();

        const std::uint32_t base = s.view_address & 0x01FFFFF0;

        // Sixteen lines of 16 bytes.
        for (std::uint32_t line = 0; line < 16; ++line) {
            const std::uint32_t at = base + line * 16;

            // The view stops at the end of main memory.
            if (!in_ram(at, 16)) {
                break;
            }

            ImGui::TextUnformatted(view_line(at).c_str());
        }
    }

    ImGui::End();
}

}  // namespace openrac::frontend::debug_overlay
