// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's prints (photo_prints.h): one texture per slot, made at its first picture and
// uploaded smooth with mipmaps.

#include "polaris/features/ui/photo_prints.h"

#include <array>

#include "polaris/gpu/texture.h"

namespace openrac::renderer::ui::photo_prints {
namespace {

// Returns each slot's texture. Only the render thread uses them.
std::array<gpu::Texture, kSlots>& textures() {
    static std::array<gpu::Texture, kSlots> slots;

    return slots;
}

}  // namespace

unsigned put(int slot, int width, int height, std::span<const std::uint8_t> rgba) {
    // Out of range, or not a whole picture.
    if (slot < 0 || slot >= kSlots || width <= 0 || height <= 0
        || rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        return 0;
    }

    gpu::Texture& texture = textures()[static_cast<std::size_t>(slot)];

    texture.write(width, height, rgba, gpu::Filter::Smooth);

    return texture.id();
}

void release() {
    // An empty slot has nothing to free.
    for (gpu::Texture& texture : textures()) {
        texture.release();
    }
}

}  // namespace openrac::renderer::ui::photo_prints
