// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Own cached colour textures independently of the original texture pool.

#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

#include "polaris/assets/textures/texture_filter.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::enhanced {
// Installs the optional colour provider once, after a supported graphics context is current.
void install_texture_upscaler(renderer::TexturePool& textures);

// Immutable 2x RGB textures. Original alpha, mipmaps and non-colour uses stay in the pool.
class TextureUpscaler final : public renderer::UpscaledTextureColours {
public:
    unsigned prepare(
        unsigned source, int width, int height, unsigned wrap, std::uint64_t frame
    ) override;
    void forget(unsigned source) override;
    void clear_cache() override;
    void release() override;

    // Returns the bytes the cache holds.
    std::size_t cache_bytes() const { return m_cache_bytes; }

    // Returns the number of textures built.
    std::uint64_t cache_builds() const { return m_cache_builds; }

    // Most bytes the cache may hold.
    static constexpr std::size_t kCacheBudget = std::size_t{64} * 1024 * 1024;

private:
    // One cached texture: a copy per wrap mode.
    struct Entry {
        // Upscaled textures by wrap mode.
        std::array<renderer::gpu::Texture, 4> textures;
        std::size_t bytes = 0;        // Bytes it holds.
        std::uint64_t last_used = 0;  // Frame it was last used.
    };

    // Builds the upscaled copy of `source`. Empty with `error` set when it cannot.
    renderer::gpu::Texture create(
        unsigned source, int width, int height, unsigned wrap, std::string& error
    );
    // Builds the shader of wrap mode `wrap` on first use. False with
    // `error` set when the build fails.
    bool build_shader(unsigned wrap, std::string& error);
    // Frees old entries until `bytes` fit. False when they never can.
    bool reserve(std::size_t bytes, std::uint64_t frame);
    // Frees `entry`'s textures.
    void release(Entry& entry);

    // Returns the bytes an upscaled `width` by `height` texture takes.
    static constexpr std::size_t byte_size(int width, int height) {
        return static_cast<std::size_t>(width) * height * 16;  // 2x width/height, RGBA8
    }

    std::array<renderer::Shader, 4> m_shaders;  // Four wrap combinations.
    renderer::gpu::Buffer m_buffer;             // Scratch buffer, as large as was ever needed.
    // Entries by source texture.
    std::unordered_map<unsigned, Entry> m_cache;
    std::size_t m_cache_bytes = 0;     // Bytes the cache holds.
    std::uint64_t m_cache_builds = 0;  // Textures built.
};
}  // namespace openrac::enhanced
