// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's prints (photo_prints.h): one texture per slot, made at its first picture and
// uploaded smooth with mipmaps.

#include "renderer/ui/photo_prints.h"

#include <array>

#include "renderer/frame/colour_transfer.h"
#include "renderer/gl/gl.h"

namespace openrac::renderer::ui::photo_prints {
namespace {

using namespace openrac::gl;

// Returns each slot's texture; 0 for an empty slot. Only the render thread uses them.
std::array<GLuint, kSlots>& textures() {
    static std::array<GLuint, kSlots> slots{};

    return slots;
}

}  // namespace

unsigned put(int slot, int width, int height, std::span<const std::uint8_t> rgba) {
    // Out of range, or not a whole picture.
    if (slot < 0 || slot >= kSlots || width <= 0 || height <= 0
        || rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        return 0;
    }

    GLuint& texture = textures()[static_cast<std::size_t>(slot)];

    // The slot's first picture: its texture.
    if (texture == 0) {
        glGenTextures(1, &texture);
    }

    upload_rgba8_smooth(texture, width, height, rgba);

    return texture;
}

void release() {
    // Each slot's texture, once made.
    for (GLuint& texture : textures()) {
        // Never made: nothing to free.
        if (texture != 0) {
            glDeleteTextures(1, &texture);
        }

        texture = 0;
    }
}

}  // namespace openrac::renderer::ui::photo_prints
