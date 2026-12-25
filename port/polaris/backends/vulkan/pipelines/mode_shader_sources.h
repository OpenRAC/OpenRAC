// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Replaces marked feature uniforms with pipeline specialization constants across graphics stages.
// Each mode keeps its uniform too, under another name: a pipeline made before its draw's modes are
// known reads them from there (kLiveModesConstant).

#pragma once
#include <algorithm>

#include "polaris/backends/vulkan/pipelines/material_shader_sources.h"
#include "polaris/backends/vulkan/pipelines/shader_specialization.h"
#include "polaris/core/shader_modes.h"

namespace openrac::vk::shader_transforms {
// A program's sources with its feature modes turned into specialisation constants.
struct ModeSources {
    std::string vertex, fragment;    // The rewritten sources; empty when there are no modes.
    std::vector<std::string> names;  // The mode names, in constant id order.
    std::string error;               // A variant declaration that cannot be represented.
};

// Returns what stands for the declaration of mode `name` on line `line`: its constant `id` and its
// uniform, and the name as whichever of the two the pipeline reads. The stage's first declaration
// that its #if lines keep also declares the flag that chooses. The lines after it keep their
// numbers.
inline std::string mode_declaration(const std::string& name, std::size_t id, std::size_t line) {
    const std::string live = std::string(detail::kLiveModePrefix) + name;
    const std::string flag = "\n#ifndef OPENRAC_LIVE_MODES\n#define OPENRAC_LIVE_MODES\n"
                             "layout(constant_id = "
                             + std::to_string(detail::kLiveModesConstant)
                             + ") const bool openrac_live_modes = false;\n#endif\n";

    return flag + "layout(constant_id = " + std::to_string(id) + ") const int openrac_fixed_" + name
           + " = 0;\nuniform int " + live + ";\n#define " + name + " (openrac_live_modes ? " + live
           + " : openrac_fixed_" + name + ")\n#line " + std::to_string(line) + "\n";
}

// Rewrites marked feature uniforms as constants fixed by every graphics pipeline variant.
// Per-draw material data stays in its material buffer; CPU mode values are placed by place_modes.
inline ModeSources mode_sources(
    const std::string& vertex, const std::string& fragment, bool materials
) {
    ModeSources out;
    std::vector<std::string> marked;

    renderer::shader_modes::append_names(vertex, marked);
    renderer::shader_modes::append_names(fragment, marked);

    // A shader with no mode names needs no specialised copy.
    if (marked.empty()) {
        return out;
    }

    out.vertex = vertex;
    out.fragment = fragment;

    // Each marked name becomes a specialisation constant, so each pipeline variant fixes its value.
    for (const std::string& name : marked) {
        // Material fields vary within one draw and are not global pipeline features.
        if (materials && material_takes(vertex, name)) {
            continue;
        }

        // Exceeding the key's capacity must not silently leave a feature dynamic.
        if (out.names.size() == detail::kModeConstants) {
            out.error = "too many shader feature modes for a pipeline variant";
            return out;
        }

        const std::size_t id = detail::kModeConstantBase + out.names.size();
        bool declared = false;

        // The name may be declared in either stage; both get the same constant id.
        for (std::string* source : {&out.vertex, &out.fragment}) {
            const auto [from, to] = renderer::shader_modes::declaration(*source, name);

            // This stage does not declare the name.
            if (from == std::string::npos) {
                continue;
            }

            const auto line = static_cast<std::size_t>(
                1
                + std::count(
                    source->begin(), source->begin() + static_cast<std::ptrdiff_t>(from), '\n'
                )
            );

            source->replace(from, to - from, mode_declaration(name, id, line));
            declared = true;
        }

        // Only names that some stage declares take a constant id.
        if (declared) {
            out.names.push_back(name);
        }
    }

    return out;
}

}  // namespace openrac::vk::shader_transforms
