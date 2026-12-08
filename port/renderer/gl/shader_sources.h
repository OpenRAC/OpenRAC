// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Backend-independent source transformations shared by runtime shaders and build recipes.

#pragma once
#include <string>
#include <string_view>

namespace openrac::renderer {
// Returns `source` with its upscaled-colour marker comment replaced: by the enhanced sampler when
// `enhanced`, by a plain texture read otherwise. Shared with the build tool; GL/ES keep their own
// translation and precision path.
std::string shader_fragment_source(std::string_view source, bool enhanced);

// Returns `source` with OPENRAC_ENHANCED_RENDERING defined after its first line when `enhanced`.
std::string shader_enhanced_source(std::string_view source, bool enhanced);
}  // namespace openrac::renderer
