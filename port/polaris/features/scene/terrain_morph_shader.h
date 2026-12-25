// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <string>

#include "scene_shaders.h"

namespace openrac::scene {
inline std::string terrain_morph_vertex(std::string source) {
    source.insert(source.find('\n') + 1, "#define OPENRAC_TERRAIN_MORPH 1\n");
    source.insert(source.find("void main()"), shaders::terrain_morph_glsl);
    return source;
}
}  // namespace openrac::scene
