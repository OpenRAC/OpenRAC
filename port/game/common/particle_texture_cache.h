// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A cache that turns a particle's pixel and palette addresses into a texture id, so one extraction
// pass makes each texture once.

#pragma once

#include <cstdint>
#include <vector>

namespace openrac::game {

// The textures made in one particle extraction pass, keyed by their pixel and palette addresses.
//
// Use only within one particle extraction pass, while game RAM is immutable.
// Addresses are not content identities: never retain this cache between passes.
class ParticleTextureCache {
public:
    // Returns the texture for the `pixels` and `palette` addresses, calling `uncached(pixels,
    // palette)` to make it the first time the pair is seen in this pass.
    template <class Resolve>
    std::uint32_t resolve(std::uint32_t pixels, std::uint32_t palette, Resolve&& uncached) {
        // The palette address goes in the high 32 bits, so one key holds both addresses.
        const std::uint64_t address = (std::uint64_t(palette) << 32) | pixels;

        // A texture already made this pass is reused rather than made again.
        for (const Entry& entry : m_entries) {
            // The pair was made earlier in this pass.
            if (entry.address == address) {
                return entry.texture;
            }
        }

        const std::uint32_t texture = uncached(pixels, palette);

        m_entries.push_back({address, texture});

        return texture;
    }

private:
    // One texture made in this pass and the addresses it was made from.
    struct Entry {
        // The palette address in the high 32 bits, the pixel address in the low.
        std::uint64_t address;
        // The texture id `uncached` returned.
        std::uint32_t texture;
    };

    // The textures made so far in this pass, in the order they were made.
    std::vector<Entry> m_entries;
};

}  // namespace openrac::game
