// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The object viewer's fragment shader source: object_preview.frag with a lighting provider's code
// and the glass composite inserted at its `// PREVIEW_LIGHTING` marker.

#pragma once

#include <string>
#include <string_view>

#include "scene_shaders.h"

namespace openrac::scene {
// Returns the fragment shader with `lighting` (GLSL defining preview_illumination) and the glass
// composite inserted before the marker, in that order.
inline std::string object_preview_fragment(std::string_view lighting) {
    std::string source = shaders::object_preview_frag;

    source.insert(source.find("// PREVIEW_LIGHTING"), lighting);
    source.insert(source.find("// PREVIEW_LIGHTING"), shaders::glass_composite_glsl);
    return source;
}
}  // namespace openrac::scene
