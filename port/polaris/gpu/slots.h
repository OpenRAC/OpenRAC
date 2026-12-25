// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the world's big shaders read besides their constants: numbered places that every program
// shares, so what many draws read is set once. A sampler's constant names its place (Shader::set).
// A renderer with a few draws of its own lists what they read in gpu::Draw instead.

#pragma once

#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer::gpu {

// How many textures the draws can read at once.
inline constexpr unsigned kTextureSlots = 32;

// Makes texture place `slot` hold the picture `texture`; 0 empties it.
void use_texture(unsigned slot, unsigned texture);

// The same, for a texture of this folder.
inline void use_texture(unsigned slot, const Texture& texture) {
    use_texture(slot, texture.id());
}

// Makes texel place `slot` hold `records`, the texture through which a buffer is read; 0 empties it.
// The texel places are apart from the texture places, so a number may be in use in both.
void use_texels(unsigned slot, unsigned records);

// The same, for records of this folder.
inline void use_texels(unsigned slot, const TexelBuffer& records) {
    use_texels(slot, records.texture());
}

// Makes storage place `slot` hold `buffer`, which the shaders of that place read or write.
void use_storage(unsigned slot, unsigned buffer);

// The same, for a buffer of this folder.
inline void use_storage(unsigned slot, const Buffer& buffer) {
    use_storage(slot, buffer.id());
}

// The same, for records.
inline void use_storage(unsigned slot, const TexelBuffer& records) {
    use_storage(slot, records.buffer());
}

}  // namespace openrac::renderer::gpu
