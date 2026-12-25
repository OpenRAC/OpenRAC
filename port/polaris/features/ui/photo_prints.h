// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's prints: the pictures its preview and gallery show (the last photo, the one in
// view, the one before it), each a texture in a numbered slot, drawn with polaris/gpu.
// Made at the first use and
// freed by release(), while the graphics device is open.

#pragma once

#include <cstdint>
#include <span>

namespace openrac::renderer::ui::photo_prints {

// The numbered slots, one per print the preview and gallery show.
inline constexpr int kSlots = 3;

// Puts an RGBA picture, its top row first, in `slot` (0 to kSlots - 1), with mipmaps so it
// shrinks smoothly. Its texture, whose first row is the picture's top; 0 when it is empty.
unsigned put(int slot, int width, int height, std::span<const std::uint8_t> rgba);

// Frees the slots' textures (the graphics device is open).
void release();

}  // namespace openrac::renderer::ui::photo_prints
