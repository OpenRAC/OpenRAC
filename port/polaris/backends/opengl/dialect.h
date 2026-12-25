// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What differs between the two kinds of OpenGL: the desktop's (4.1 core, Windows and Linux) and
// OpenGL ES (3.2, Android). Nothing else in this folder asks which one runs.

#pragma once

#include <string>
#include <string_view>

#include "polaris/backends/opengl/calls.h"

namespace openrac::renderer::gpu::opengl {

// What the open context is and what it can do beyond the required functions.
struct Dialect {
    bool es = false;                    // OpenGL ES instead of the desktop's.
    bool s3tc = false;                  // Textures in the BC1 to BC3 blocks.
    bool bptc = false;                  // Textures in the BC6 and BC7 blocks.
    bool astc = false;                  // Textures in ASTC blocks.
    bool astc_hdr = false;              // The same with floats.
    bool depth_clamp = false;           // GL_DEPTH_CLAMP.
    bool clip_distance = false;         // gl_ClipDistance in shaders.
    bool anisotropy = false;            // GL_TEXTURE_MAX_ANISOTROPY.
    bool linear_interpolation = false;  // `noperspective` in shaders.
    bool links_aside = false;           // Links programs without holding up the calls after.
};

// Reads the dialect of the current context and loads its optional functions into `calls`, which
// has the required ones already.
[[nodiscard]] Dialect read_dialect(Loader load, Calls& calls);

// Returns `source`, a stage written for the desktop's OpenGL 4.1, as `dialect` takes it.
[[nodiscard]] std::string stage_text(std::string_view source, const Dialect& dialect);

}  // namespace openrac::renderer::gpu::opengl
