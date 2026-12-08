// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#pragma once

#include <string>
#include <string_view>

#include "scene_shaders.h"

namespace openrac::scene {
inline std::string object_preview_fragment(std::string_view lighting) {
    std::string source = shaders::object_preview_frag;

    source.insert(source.find("// PREVIEW_LIGHTING"), lighting);
    source.insert(source.find("// PREVIEW_LIGHTING"), shaders::glass_composite_glsl);
    return source;
}
}  // namespace openrac::scene
