// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "renderer/ui/photo_prints.h"

#include <array>

#include "renderer/gl/gl.h"

namespace openrac::renderer::ui::photo_prints {
namespace {

using namespace openrac::gl;

std::array<GLuint, kSlots> g_textures{};

}  // namespace

unsigned put(int slot, int width, int height, std::span<const std::uint8_t> rgba) {
    // Out of range, or not a whole picture.
    if (slot < 0 || slot >= kSlots || width <= 0 || height <= 0
        || rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        return 0;
    }
    GLuint& texture = g_textures[static_cast<std::size_t>(slot)];
    // The slot's first picture: its texture.
    if (texture == 0) {
        glGenTextures(1, &texture);
    }
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        static_cast<GLint>(GL_RGBA8),
        width,
        height,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        rgba.data()
    );
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR_MIPMAP_LINEAR)
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

void release() {
    // Each slot's texture, once made.
    for (GLuint& texture : g_textures) {
        // Never made: nothing to free.
        if (texture != 0) {
            glDeleteTextures(1, &texture);
        }
        texture = 0;
    }
}

}  // namespace openrac::renderer::ui::photo_prints
