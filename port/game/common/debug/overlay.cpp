// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's state and the helpers its panels share (debug/overlay.h).

#include "debug/overlay.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <imgui.h>
#include <string>
#include <unordered_map>

#include "openrac/guest.h"

// The editor's moby class names (cmake/Games.cmake, from extractor/moby_classes.tsv).
// NOLINTNEXTLINE(readability-identifier-naming): a CMake-generated symbol, a frozen name (Games.cmake)
extern const char* const openrac_moby_class_names;

namespace openrac::frontend::debug_overlay {

// The overlay's one state (overlay.h); only the window's thread touches it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions carry no state pointer; renamed when the overlay's state becomes an object (11.4)
State s;

float dp(float v) {
    return v * s.ui_scale;
}

// Red, green, grey and yellow as RGBA from 0 to 1, for the panels' text.
const ImVec4 kRed{1.0f, 0.35f, 0.3f, 1.0f};
const ImVec4 kGreen{0.45f, 0.9f, 0.45f, 1.0f};
const ImVec4 kDim{0.6f, 0.6f, 0.65f, 1.0f};
const ImVec4 kYellow{1.0f, 0.9f, 0.35f, 1.0f};

// ---- Reading the game's memory ----

bool in_ram(std::uint32_t address, std::uint32_t size) {
    address = openrac_guest_ram_address_for_size(address, static_cast<std::uint32_t>(s.ram.size()));
    return static_cast<std::size_t>(address) + size <= s.ram.size();
}

const std::unordered_map<int, std::string>& class_names() {
    static const std::unordered_map<int, std::string> names = [] {
        std::unordered_map<int, std::string> map;
        const char* at = openrac_moby_class_names;

        // One line a class, "<number>\t<name>"; the table ends at its last line or at its NUL.
        while (at != nullptr && *at != '\0') {
            const char* end = std::strchr(at, '\n');

            // The last line has no newline after it, so it runs to the NUL.
            const std::string line(
                at, end != nullptr ? static_cast<std::size_t>(end - at) : std::strlen(at)
            );
            const std::size_t tab = line.find('\t');

            // A line starting with '#' is a remark, and one with no tab names no class.
            if (!line.empty() && line[0] != '#' && tab != std::string::npos) {
                map[std::atoi(line.c_str())] = line.substr(tab + 1);
            }

            // After the last line there is nothing more to read.
            at = end != nullptr ? end + 1 : nullptr;
        }

        return map;
    }();

    return names;
}

std::string class_name(int id) {
    const auto found = class_names().find(id);

    // A class the table does not name has the empty name.
    return found != class_names().end() ? found->second : std::string();
}

std::string function_name(std::uint32_t address) {
    // Address 0 is no function at all.
    if (address == 0) {
        return "none";
    }

    const char* name = openrac_guest_function_name(address);

    // A function with no C has no name, only its address.
    return name != nullptr ? std::format("{:#x} {}", address, name)
                           : std::format("{:#x} (no C)", address);
}

const host::LiveMoby* hero() {
    // The hero is the first live moby the tick lists with his class.
    for (const host::LiveMoby& m : s.state.mobys) {
        // Class 0 is the hero's class (assumed).
        if (m.class_id == 0) {
            return &m;
        }
    }

    return nullptr;
}

const host::LiveMoby* selected_moby() {
    // The selection is kept by address, so it is looked up among this tick's mobys.
    for (const host::LiveMoby& m : s.state.mobys) {
        // The selected moby is still alive this tick.
        if (m.address == s.selected) {
            return &m;
        }
    }

    return nullptr;
}

float distance(const host::LiveMoby& a, const host::LiveMoby& b) {
    // A moby's position is its matrix's translation, elements 12 to 14 (assumed).
    const float dx = a.matrix[12] - b.matrix[12];
    const float dy = a.matrix[13] - b.matrix[13];
    const float dz = a.matrix[14] - b.matrix[14];

    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::string megabytes(std::uint64_t bytes) {
    // A megabyte here is 1024 times 1024 bytes.
    return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

void row(const char* label, const std::string& value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(value.c_str());
}

}  // namespace openrac::frontend::debug_overlay
