// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared enhanced preamble and upscaled-colour marker substitution for OpenGL and Vulkan sources.

#include "polaris/core/shader_sources.h"

#include "renderer_shaders.h"

namespace openrac::renderer {
std::string shader_fragment_source(std::string_view source, bool enhanced) {
    constexpr std::string_view kMarker = "// OPENRAC_UPSCALED_TEXTURE_COLOURS_SOURCE";
    std::string out(source);

    // The marker is swapped for the enhanced sampler, or for a plain texture read without it.
    if (const auto at = out.find(kMarker); at != std::string::npos) {
        out.replace(
            at,
            kMarker.size(),
            enhanced
                ? shaders::upscaled_texture_colours_glsl
                : "vec4 sample_upscaled_texture_colours(vec2 uv) { return texture(tex_T0, uv); }\n"
        );
    }

    return out;
}

std::string shader_enhanced_source(std::string_view source, bool enhanced) {
    std::string out(source);

    // The define goes after the source's first line, so it follows a `#version` there.
    if (enhanced && !out.empty()) {
        out.insert(out.find('\n') + 1, "#define OPENRAC_ENHANCED_RENDERING 1\n");
    }

    return out;
}
}  // namespace openrac::renderer
