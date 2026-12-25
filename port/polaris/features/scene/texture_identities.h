// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The material identities of a level's pictures, kept between runs so a level load does not hash
// every picture again. The identity is materials::texture_identity (SHA-256 of the pixels); the
// cache finds it by a 128-bit XXH3 of the same bytes, which is far cheaper to work out.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

#include "common/result.h"
#include "polaris/assets/textures/texture.h"

namespace openrac::scene {

// The identities of earlier runs, read from one file, and the ones found during this load.
//
// The key is the picture's content, so a stale file can only miss, never give a wrong identity.
// Used by one thread at a time (the level load).
class TextureIdentities {
public:
    // Hashing below this many milliseconds in a load costs less than writing the file (measured on
    // Windows: a level of 4 pictures hashed in about 4 ms and its write took 3 to 14 ms).
    static constexpr double kWorthSavingMs = 10.0;

    // Reads `file`. A missing, unreadable or malformed file starts the cache empty. save() writes
    // only after at least `worth_saving_ms` of hashing.
    explicit TextureIdentities(std::filesystem::path file, double worth_saving_ms = kWorthSavingMs);

    // Returns `image`'s material identity, from the cache when its content is known; empty for a
    // malformed image, as materials::texture_identity.
    [[nodiscard]] std::string identity(const renderer::Rgba8Image& image);

    // Writes the file again when this load found an identity it did not hold, and hashing them took
    // long enough to be worth the write; else does nothing. Identities this load did not ask for
    // are left out, so the file does not grow with every change of the level.
    [[nodiscard]] Result<void> save() const;

    // Returns how many identities were found in the cache.
    [[nodiscard]] std::size_t hits() const { return m_hits; }

    // Returns how many identities were worked out.
    [[nodiscard]] std::size_t misses() const { return m_misses; }

private:
    // XXH3's 128-bit hash of a picture's size and pixels, high half first.
    using Key = std::array<std::uint64_t, 2>;

    // Hashes a Key for the map: its low half is already well mixed.
    struct KeyHash {
        std::size_t operator()(const Key& key) const noexcept {
            return static_cast<std::size_t>(key[1]);
        }
    };

    // One picture's identity, and whether this load asked for it.
    struct Known {
        std::string identity;
        bool used = false;
    };

    // Reads the file's lines into m_known; stops at the first malformed one.
    void read();

    std::filesystem::path m_file;                     // Where the cache lives.
    std::unordered_map<Key, Known, KeyHash> m_known;  // By content key.
    bool m_changed = false;                           // Whether a new identity was added.
    std::size_t m_hits = 0;                           // Identities found in m_known.
    std::size_t m_misses = 0;                         // Identities hashed this load.
    double m_worth_saving_ms;                         // Hashing time worth a write.
    double m_hash_ms = 0.0;                           // Time spent hashing them.
};

// The cache file of the level in `level_dir`: one file per level folder in the port's cache folder.
[[nodiscard]] std::filesystem::path texture_identities_file(const std::filesystem::path& level_dir);

}  // namespace openrac::scene
