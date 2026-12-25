// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Records the shaders look up by their number.

#pragma once

#include <cstddef>
#include <span>

#include "polaris/gpu/buffer.h"
#include "polaris/gpu/format.h"

namespace openrac::renderer::gpu {

// A buffer that shaders read as one long row of texels (texelFetch). It takes a texture place
// (use_texture with texture()), and a compute program can write it as storage (use_storage with
// buffer()). The destructor frees nothing: release() does, while the graphics device is open.
class TexelBuffer {
public:
    // Replaces everything in it with `bytes`, whole texels of `format`.
    void write(std::span<const std::byte> bytes, Format format, Usage usage);

    // Makes it hold `size` bytes for the GPU to fill. What it held is gone.
    void reserve(std::size_t size, Format format, Usage usage);

    // Replaces the bytes from `offset` on with `bytes`, which must fit in it.
    void update(std::size_t offset, std::span<const std::byte> bytes);

    // Frees it.
    void release();

    // The backend's name of what the shaders read as a texture; 0 before the first write.
    [[nodiscard]] unsigned texture() const { return m_texture; }

    // The backend's name of the bytes; 0 before the first write.
    [[nodiscard]] unsigned buffer() const { return m_buffer.id(); }

    // How many bytes it holds.
    [[nodiscard]] std::size_t size() const { return m_buffer.size(); }

private:
    // Shows the buffer to the shaders as texels of `format`.
    void show(Format format);

    Buffer m_buffer;
    unsigned m_texture = 0;
    Format m_format = Format::Rgba8;  // How the texture shows the buffer.
};

}  // namespace openrac::renderer::gpu
