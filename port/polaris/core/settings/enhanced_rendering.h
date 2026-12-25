// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Whether this run makes the enhanced renderer (probe lighting, modern shadows, ambient occlusion:
// port/polaris/enhanced). It is off by default, and then nothing of it is created: the game draws exactly
// as a build without it.

#pragma once

namespace openrac::renderer {

// Returns whether it was chosen: by set_enhanced_rendering(), else by OPENRAC_ENHANCED=1 or
// OPENRAC_PROBE_GI naming a bake, for scripts and tests.
bool enhanced_rendering_enabled();

// Chooses it or not, from the `enhanced_rendering` setting. Choose before the first shader or level
// is made; it does not change during a session.
void set_enhanced_rendering(bool on);

// Returns whether it is compiled in and chosen. Ask where a resource, a pass or a menu is made, not
// in every draw.
inline bool enhanced_rendering_available() {
#if defined(OPENRAC_ENHANCED_RENDERING) && OPENRAC_ENHANCED_RENDERING
    return enhanced_rendering_enabled();
#else
    return false;
#endif
}

}  // namespace openrac::renderer
