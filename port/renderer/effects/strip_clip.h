// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The effect strip program's triangle clipping, done on the CPU (strip_clip.cpp).

#pragma once

#include <array>
#include <vector>

#include "renderer/renderer.h"

namespace openrac::renderer {

// The cut Ratchet & Clank's strip program makes on VU1 (its entry 0xE; EffectStrip::vu_clip),
// done on the CPU so the port draws the triangles the GS drew. The program puts each vertex in
// clip space with the matrix `clip` (columns, as VU1 holds it) and tests it with CLIP:
// - a triangle with no vertex past x = +-w, y = +-w or z = -w is drawn whole;
// - one with all three vertices past the same of those planes is dropped, and so is one with all
//   three past the same x or y plane once x and y are taken 3 times (wholly off the screen);
// - any other is cut at z = -w, x = -w, x = w, y = -w, y = w in that order and drawn as a fan.
// A new vertex lies on the edge at the place the plane cuts it in clip space: its position, ST
// and colour are mixed by that amount, the colour cut to whole numbers as the program does.
// The far plane is not cut. Appends the triangles of `triangle` to `out`.
void clip_strip_triangle(
    const std::array<float, 16>& clip,
    const std::array<EffectVertex, 3>& triangle,
    std::vector<EffectVertex>& out
);

}  // namespace openrac::renderer
