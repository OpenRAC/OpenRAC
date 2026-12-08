// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Authored shader feature markers and scalar declarations shared by OpenGL and Vulkan variants.

#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openrac::renderer::shader_modes {

// The marker of a shader's mode uniforms (pipeline variants): a comment line
// "// openrac_mode: name name ...". A mode is a scalar `uniform int` that picks the code a draw
// runs and keeps its value over many draws (a pass, a setting, a level).
inline constexpr std::string_view kModeMarker = "// openrac_mode:";

// Returns whether `c` may be part of a GLSL name.
inline bool glsl_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Adds the names `source` marks as modes to `names`, each once, in the order named.
inline void append_names(const std::string& source, std::vector<std::string>& names) {
    // Each marker line names its modes after the marker text.
    for (std::size_t at = source.find(kModeMarker); at != std::string::npos;
         at = source.find(kModeMarker, at + 1)) {
        std::size_t i = at + kModeMarker.size();

        // Each name up to the line's end, between spaces or commas.
        while (i < source.size() && source[i] != '\n') {
            // Spaces, commas and any other separator between names are stepped over.
            if (!glsl_name_char(source[i])) {
                ++i;
                continue;
            }

            const std::size_t from = i;

            // The name runs to the first character a GLSL name cannot hold.
            while (i < source.size() && glsl_name_char(source[i])) {
                ++i;
            }

            std::string name = source.substr(from, i - from);

            // A name marked twice, here or in another source, is kept once.
            if (std::find(names.begin(), names.end(), name) == names.end()) {
                names.push_back(std::move(name));
            }
        }
    }
}

// Finds the declaration `uniform int <name>;` in `source` (any whitespace between); its start
// and the place past its semicolon, or npos twice.
inline std::pair<std::size_t, std::size_t> declaration(
    const std::string& source, std::string_view name
) {
    constexpr std::string_view kKeyword = "uniform";
    constexpr std::string_view kInteger = "int";

    const auto space = [&](std::size_t i) {
        return i < source.size() && std::isspace(static_cast<unsigned char>(source[i])) != 0;
    };

    // Every "uniform" in the source is a candidate until a part of the pattern fails.
    for (std::size_t at = source.find(kKeyword); at != std::string::npos;
         at = source.find(kKeyword, at + 1)) {
        std::size_t i = at + kKeyword.size();

        // A "uniform" inside a longer name, or not followed by space, is not the keyword.
        if ((at > 0 && glsl_name_char(source[at - 1])) || !space(i)) {
            continue;
        }

        // Any whitespace may sit between the keyword and the type.
        while (space(i)) {
            ++i;
        }

        // Only an `int` uniform can be a mode.
        if (source.compare(i, kInteger.size(), kInteger) != 0 || !space(i + kInteger.size())) {
            continue;
        }

        i += kInteger.size();

        // Any whitespace may sit between the type and the name.
        while (space(i)) {
            ++i;
        }

        // Another uniform's name does not match.
        if (source.compare(i, name.size(), name) != 0) {
            continue;
        }

        i += name.size();

        // Whitespace may sit between the name and the semicolon.
        while (space(i)) {
            ++i;
        }

        // The declaration ends with its semicolon; a longer name or an array does not match.
        if (i < source.size() && source[i] == ';') {
            return {at, i + 1};
        }
    }

    return {std::string::npos, std::string::npos};
}

}  // namespace openrac::renderer::shader_modes
