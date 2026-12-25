// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level pictures' identity cache (texture_identities.h).
//
// The file is text: a first line naming the format, then one line per picture, its key as 32
// hexadecimal digits (the high half first), a space, and its identity as 64 hexadecimal digits.

#include "polaris/features/scene/texture_identities.h"

#include <charconv>
#include <chrono>
#include <fstream>
#include <optional>
#include <string_view>

#include "common/cache_folder.h"
#include "common/staged_file.h"
#include "materials/catalog.h"

#define XXH_INLINE_ALL  // NOLINT(readability-identifier-naming): xxHash's own switch
#include <xxhash.h>

namespace openrac::scene {
namespace {

// The file's first line; a file with another first line is not read.
constexpr std::string_view kHeader = "openrac texture identities 1";

// Digits of a key half and of an identity (a SHA-256 in hexadecimal).
constexpr std::size_t kHalfDigits = 16;
constexpr std::size_t kIdentityDigits = 64;

// A line's length: two key halves, a space and an identity.
constexpr std::size_t kLineDigits = 2 * kHalfDigits + 1 + kIdentityDigits;

// Bits in a byte, for the little-endian size words.
constexpr unsigned kByteBits = 8;

// The hexadecimal digits, lower case as materials::texture_identity writes them.
constexpr std::string_view kDigits = "0123456789abcdef";

// Bits a hexadecimal digit holds, and the mask of one.
constexpr unsigned kNibbleBits = 4;
constexpr std::uint64_t kNibbleMask = 0xF;

// Bytes of one RGBA8 texel.
constexpr std::size_t kTexelBytes = 4;

// The base of the file's numbers.
constexpr int kHexBase = 16;

// Returns `text`'s value as one hexadecimal number, or nothing when it is not one.
std::optional<std::uint64_t> hex_value(std::string_view text) {
    std::uint64_t value = 0;

    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value, kHexBase);

    // The whole text must be the number.
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }

    return value;
}

// Whether `text` is a lower-case hexadecimal identity, as materials::texture_identity writes.
bool is_identity(std::string_view text) {
    return text.size() == kIdentityDigits && text.find_first_not_of(kDigits) == text.npos;
}

// Returns the 16 lower-case hexadecimal digits of `value`.
std::string hex_digits(std::uint64_t value) {
    std::string text(kHalfDigits, '0');
    auto at = text.size();

    // One digit a nibble, from the lowest.
    while (value != 0 && at > 0) {
        text[--at] = kDigits[value & kNibbleMask];
        value >>= kNibbleBits;
    }

    return text;
}

}  // namespace

TextureIdentities::TextureIdentities(std::filesystem::path file, double worth_saving_ms)
    : m_file(std::move(file)),
      m_worth_saving_ms(worth_saving_ms) {
    read();
}

void TextureIdentities::read() {
    std::ifstream input(m_file);
    std::string line;

    // A file that is missing or of another format leaves the cache empty.
    if (!std::getline(input, line) || line != kHeader) {
        return;
    }

    // Each line is one picture; a malformed one ends the reading (the file is written whole).
    while (std::getline(input, line)) {
        const std::string_view text = line;

        // The line's parts sit at fixed places.
        if (text.size() != kLineDigits || text[2 * kHalfDigits] != ' ') {
            return;
        }

        const auto high = hex_value(text.substr(0, kHalfDigits));
        const auto low = hex_value(text.substr(kHalfDigits, kHalfDigits));
        const auto identity = text.substr(2 * kHalfDigits + 1);

        // A key that does not parse, or an identity of another form, is not trusted.
        if (!high || !low || !is_identity(identity)) {
            return;
        }

        m_known[{*high, *low}] = {.identity = std::string(identity), .used = false};
    }
}

std::string TextureIdentities::identity(const renderer::Rgba8Image& image) {
    // A malformed image has no identity, and is not cached.
    if (image.width <= 0 || image.height <= 0
        || image.pixels.size()
               != static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height)
                      * kTexelBytes) {
        return {};
    }

    // The key covers the size as materials::texture_identity does: two little-endian 32-bit words.
    std::array<std::uint8_t, 2 * sizeof(std::uint32_t)> size{};

    // Width first, then height.
    for (std::size_t axis = 0; axis < 2; ++axis) {
        const auto value = static_cast<std::uint32_t>(axis == 0 ? image.width : image.height);

        // Byte n holds bits 8n to 8n+7.
        for (unsigned byte = 0; byte < sizeof(value); ++byte) {
            size[axis * sizeof(value) + byte] =
                static_cast<std::uint8_t>(value >> (byte * kByteBits));
        }
    }

    XXH3_state_t state;

    XXH3_INITSTATE(&state);
    XXH3_128bits_reset(&state);
    XXH3_128bits_update(&state, size.data(), size.size());
    XXH3_128bits_update(&state, image.pixels.data(), image.pixels.size());
    const XXH128_hash_t digest = XXH3_128bits_digest(&state);
    const Key key{digest.high64, digest.low64};

    // A picture of an earlier run needs no hashing.
    if (const auto found = m_known.find(key); found != m_known.end()) {
        ++m_hits;
        found->second.used = true;

        return found->second.identity;
    }

    const auto start = std::chrono::steady_clock::now();
    auto identity = materials::texture_identity(image.width, image.height, image.pixels);

    m_hash_ms +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++m_misses;
    m_known.emplace(key, Known{.identity = identity, .used = true});
    m_changed = true;

    return identity;
}

Result<void> TextureIdentities::save() const {
    // Nothing new, or so little that hashing it again next time is cheaper than the write.
    if (!m_changed || m_hash_ms < m_worth_saving_ms) {
        return {};
    }

    auto staged = StagedFile::create(m_file);

    // A cache folder that cannot be written leaves the next load to hash again.
    if (!staged) {
        return unexpected(staged.error());
    }

    // This load's pictures go into the staged file, then over the old one.
    {
        std::ofstream output(staged->path(), std::ios::binary);

        output << kHeader << '\n';

        // One line a picture, in no particular order.
        for (const auto& [key, known] : m_known) {
            // A picture the level no longer has is dropped.
            if (known.used) {
                output << hex_digits(key[0]) << hex_digits(key[1]) << ' ' << known.identity << '\n';
            }
        }

        // A short write is not published.
        if (!output.flush()) {
            return unexpected(Error{"cannot write the texture identity cache"});
        }
    }

    return staged->publish();
}

std::filesystem::path texture_identities_file(const std::filesystem::path& level_dir) {
    // The folder's absolute path names the file, so two installs of a level do not mix.
    std::error_code error;
    const auto absolute = std::filesystem::absolute(level_dir, error);
    const auto text = (error ? level_dir : absolute).generic_u8string();
    const auto name = XXH3_64bits(text.data(), text.size());

    return cache_folder() / "texture_identities" / (hex_digits(name) + ".txt");
}

}  // namespace openrac::scene
