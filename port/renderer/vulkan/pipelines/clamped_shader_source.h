// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adds the fragment clamp used by normalized colour targets without changing shader interfaces.

#pragma once
#include <optional>
#include <regex>
#include <string>

namespace openrac::vkgl::shader_transforms {
// Returns `source` with its colour output clamped to 0..1, or nothing when it has no single colour
// output or no main function.
inline std::optional<std::string> clamped_fragment_source(const std::string& source) {
    static const std::regex output(
        R"(layout\s*\(\s*location\s*=\s*0\s*\)\s*out\s+vec4\s+([A-Za-z_][A-Za-z_0-9]*)\s*;)"
    );
    static const std::regex entry(R"(\bvoid\s+main\s*\(\s*(void)?\s*\))");
    // Or its one output without a location (location 0 then).
    static const std::regex lone(R"((^|\n)\s*out\s+vec4\s+([A-Za-z_][A-Za-z_0-9]*)\s*;)");
    std::smatch match;
    std::string colour;

    // The colour output is the one at location 0.
    if (std::regex_search(source, match, output)) {
        colour = match[1];
    } else {
        // Only when there is exactly one.
        const std::sregex_iterator first(source.begin(), source.end(), lone);
        const std::sregex_iterator end;

        // Without a location 0 output, a single unlocated output is the colour.
        if (first != end && std::next(first) == end) {
            colour = (*first)[2];
        }
    }

    // Without a colour output and a main function there is nothing to clamp.
    if (colour.empty() || !std::regex_search(source, entry)) {
        return std::nullopt;
    }

    // The program's own main runs first, then its colour is clamped. A program that defines
    // OPENRAC_LIGHT_ABOVE_WHITE keeps its RGB above 1 (docs/port/HDR.md).
    const std::string rgb_kept =
        colour + " = vec4(max(" + colour + ".rgb, 0.0), clamp(" + colour + ".a, 0.0, 1.0));";
    const std::string all_clamped = colour + " = clamp(" + colour + ", 0.0, 1.0);";
    std::string fs = std::regex_replace(source, entry, "void openrac_unclamped_main()");

    fs += "\nvoid main() {\n    openrac_unclamped_main();\n#ifdef OPENRAC_LIGHT_ABOVE_WHITE\n    "
          + rgb_kept + "\n#else\n    " + all_clamped + "\n#endif\n}\n";

    // The program learns it draws into a float frame, after its version line (which has to stay
    // the first).
    if (fs.starts_with("#version")) {
        fs.insert(fs.find('\n') + 1, "#define OPENRAC_FLOAT_FRAME 1\n");
    }

    return fs;
}
}  // namespace openrac::vkgl::shader_transforms
