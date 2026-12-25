// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Optional world-texture colour reconstruction shared by renderer backends.
#pragma once
#include <cstdint>

namespace openrac::renderer {

// The texture unit the upscaled colours are bound to (shader.cpp's upscaled_texture_colours).
inline constexpr unsigned kUpscaledTextureColoursUnit = 13;

// How world textures are filtered.
enum class TextureFilter {
    Normal,     // the texture as it is
    EdgeAware,  // with the provider's upscaled colours
    Count       // the number of filters
};

// Optional provider of upscaled texture colours. The source remains authoritative
// for alpha and minification. GPU objects are released while the context is current.
class UpscaledTextureColours {
public:
    virtual ~UpscaledTextureColours() = default;
    // Returns the GPU texture of upscaled colours for GPU texture `source` (`width` x `height`, its
    // repeat bits in `wrap`), made if needed during frame `frame`; 0 when there is none.
    virtual unsigned prepare(
        unsigned source, int width, int height, unsigned wrap, std::uint64_t frame
    ) = 0;
    // Drops what was made for GPU texture `source`, which is being freed or changed.
    virtual void forget(unsigned source) = 0;
    // Drops everything made so far.
    virtual void clear_cache() = 0;
    // Frees the GPU objects; the graphics context must be current.
    virtual void release() = 0;
};
}  // namespace openrac::renderer
