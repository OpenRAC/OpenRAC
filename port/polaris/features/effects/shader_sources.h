// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared effect source assembly for ordinary, tested, fixed and material-lit draws.

#pragma once
#include "polaris/core/shader.h"
#include "renderer_shaders.h"

namespace openrac::renderer::effect_sources {
// Returns direct.frag set up for effects (upscaled texture colours, effect fog); with `fixed`,
// the fixed variant with texturing on and distance fields and alpha tests compiled out.
inline std::string base_fragment(bool fixed) {
    std::string fragment(shaders::direct_frag);

    fragment.insert(
        fragment.find('\n') + 1,
        "#define OPENRAC_UPSCALED_TEXTURE_COLOURS 1\n#define OPENRAC_EFFECT_FOG 1\n"
    );

    // Effect packets skip HUD distance fields and alpha tests; authored strip fog remains dynamic.
    // Keep texture functions/tcc dynamic: they can differ between effect strips.
    if (fixed) {
        fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_EFFECT_FIXED 1\n");
        fragment = shader_constants(
            std::move(fragment), {{"textured", 1}, {"distance_field", 0}, {"alpha_test", 0}}
        );
    }

    return fragment;
}

// Returns effect.vert, with `extension` (GLSL that moves the position) put before its main.
inline std::string vertex(std::string_view extension) {
    std::string out(shaders::effect_vert);

    // An empty extension leaves the plain vertex shader.
    if (!extension.empty()) {
        out.insert(out.find("void main()"), extension);
        out.insert(out.find('\n') + 1, "#define OPENRAC_EFFECT_POSITION 1\n");
    }

    return out;
}

// Returns the fragment source `out` with `material`'s GLSL put before its main.
inline std::string fragment(std::string out, std::string_view material) {
    // An empty material leaves the source as it is.
    if (!material.empty()) {
        out.insert(out.find("void main()"), material);
        out.insert(out.find('\n') + 1, "#define OPENRAC_EFFECT_MATERIAL 1\n");
    }

    return out;
}

// Returns `source` with `define` set to 1 (inserted after its #version line).
inline std::string with_define(std::string source, std::string_view define) {
    source.insert(source.find('\n') + 1, "#define " + std::string(define) + " 1\n");
    return source;
}

// Returns direct.frag for untextured effects: upscaled texture colours only.
inline std::string untextured() {
    std::string out(shaders::direct_frag);

    out.insert(out.find('\n') + 1, "#define OPENRAC_UPSCALED_TEXTURE_COLOURS 1\n");
    return out;
}
}  // namespace openrac::renderer::effect_sources
