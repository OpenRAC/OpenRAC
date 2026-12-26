// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's images decoded from the game's memory (ui_images.h).
#include "game/common/frontend/ui_images.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "game/common/frontend/game_image_sources.h"
#include "openrac/guest.h"
#include "polaris/assets/textures/interface_run.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pool.h"

namespace openrac::frontend {
namespace {

// The game's stored order of a 256-colour palette to its colour order: within each 32 entries,
// entries 8 to 15 and 16 to 23 trade places (bits 3 and 4 of the index). Its own inverse.
constexpr std::uint32_t stored_entry(std::uint32_t index) {
    return ((index >> 3) & 1) != ((index >> 4) & 1) ? index ^ 0x18 : index;
}

// FNV-1a over `bytes`, continuing from `hash`.
std::uint64_t fnv(std::uint64_t hash, std::span<const std::uint8_t> bytes) {
    // Each byte goes into the hash in turn.
    for (const std::uint8_t b : bytes) {
        hash = (hash ^ b) * 0x100000001B3ull;  // the 64-bit FNV prime
    }

    return hash;
}

// Whether `image` describes a shape this decodes: 4, 8 or 32 bits, at most 4096 texels a side
// (a bound on what memory a bad description can ask for), with a palette below 32 bits.
bool readable(const openrac_game_ui_image& image) {
    const bool bits = image.bits == 4 || image.bits == 8 || image.bits == 32;

    return bits && image.width > 0 && image.height > 0 && image.width <= 4096
           && image.height <= 4096 && (image.bits == 32 || image.palette != 0);
}

// Whether `a` and `b` describe the same picture.
bool same_description(const openrac_game_ui_image& a, const openrac_game_ui_image& b) {
    return a.pixels == b.pixels && a.palette == b.palette && a.width == b.width
           && a.height == b.height && a.bits == b.bits && a.swizzled == b.swizzled;
}

// The place of `image` among `count` recent ones: its addresses' bits above a row of 16 bytes.
std::size_t recent_entry(const openrac_game_ui_image& image, std::size_t count) {
    return ((image.pixels >> 4) ^ (image.pixels >> 10) ^ (image.palette >> 4)) % count;
}

// The bytes at game address `address` in `ram`, or none when they are not all there.
std::span<const std::uint8_t> bytes_at(
    std::span<const std::uint8_t> ram, std::uint32_t address, std::size_t size
) {
    const std::uint32_t at =
        openrac_guest_ram_address_for_size(address, static_cast<std::uint32_t>(ram.size()));

    // An empty read, or one that runs past the end of memory, has no bytes.
    if (size == 0 || at >= ram.size() || ram.size() - at < size) {
        return {};
    }

    return ram.subspan(at, size);
}

// The `size` bytes at game address `address`: what the game handed over there (`sources`), else
// what `ram` holds there now; none when neither has them all.
std::span<const std::uint8_t> handed_or_held(
    const GameImageSources& sources,
    std::span<const std::uint8_t> ram,
    std::uint32_t address,
    std::size_t size
) {
    const auto kept = sources.find(address, size);

    // Bytes handed over win over memory's.
    return !kept.empty() ? kept : bytes_at(ram, address, size);
}

// The key a tick's reads of `image` are kept under: the addresses and the shape, each at its own
// shift, then the edge bytes `first` and `last` (the image's first and last 16 bytes).
std::uint64_t tick_key(
    const openrac_game_ui_image& image,
    std::span<const std::uint8_t> first,
    std::span<const std::uint8_t> last
) {
    // The key mixes the addresses and the shape, each at its own shift, then the edge bytes.
    std::uint64_t key = (std::uint64_t{image.pixels} << 32 | image.palette)
                        ^ (std::uint64_t{image.width} << 48) ^ (std::uint64_t{image.height} << 16)
                        ^ (std::uint64_t{image.bits} << 8) ^ image.swizzled;
    key = fnv(key, first);
    key = fnv(key, last);

    return key;
}

// The pixel formats of the console's chip that a picture not in rows has: what it is sent as, and what
// it is read as.
enum : std::uint8_t {
    kPixels32 = 0x00,
    kPixels16 = 0x02,
    kIndices8 = 0x13,
    kIndices4 = 0x14
};

// Whether the pixels of `image` are in the chip's order.
bool pixels_swizzled(const openrac_game_ui_image& image) {
    return (image.swizzled & OPENRAC_UI_SWIZZLED_PIXELS) != 0 && image.bits != 32;
}

// The indices of `image`, whose `pixels` are in the chip's order, in rows. The game sends half of each
// side: a 32-bit pixel is two texels of 8 bits each way, and a 16-bit one, with the sides exchanged,
// two of 4 bits.
std::vector<std::uint8_t> pixels_in_rows(
    const openrac_game_ui_image& image, std::span<const std::uint8_t> pixels
) {
    const bool bytes = image.bits == 8;
    const int across = (bytes ? image.width : image.height) / 2;
    const int down = (bytes ? image.height : image.width) / 2;

    // Buffers are counted in 64 pixels, one at least.
    return renderer::reinterpret(
        pixels.first(ui_image_pixel_bytes(image)),
        bytes ? kPixels32 : kPixels16,
        across,
        down,
        static_cast<std::uint32_t>(std::max(1, (across + 63) / 64)),
        bytes ? kIndices8 : kIndices4,
        image.width,
        image.height,
        static_cast<std::uint32_t>(std::max(1, image.width / 64))
    );
}

// Returns the indices of a 256-colour `image` and its palette in index order, undoing the stored
// order, for a PCSX2-format pack's names.
std::shared_ptr<renderer::UiIndexed> indices_of(
    const openrac_game_ui_image& image,
    std::span<const std::uint8_t> pixels,
    std::span<const std::uint8_t> palette
) {
    auto indexed = std::make_shared<renderer::UiIndexed>();

    indexed->indices.assign(pixels.begin(), pixels.end());
    indexed->palette.resize(256);  // one entry a colour

    // The palette is copied in index order, undoing the stored order.
    for (std::uint32_t i = 0; i < 256; ++i) {
        const std::uint32_t at = image.swizzled != 0 ? stored_entry(i) : i;

        std::memcpy(&indexed->palette[i], palette.data() + static_cast<std::size_t>(at) * 4, 4);
    }

    return indexed;
}

}  // namespace

std::size_t ui_image_pixel_bytes(const openrac_game_ui_image& image) {
    // A description this cannot hold has no pixels to read.
    if (!readable(image)) {
        return 0;
    }

    // Bits to bytes, rounded up to a whole byte.
    return (std::size_t{image.width} * image.height * image.bits + 7) / 8;
}

std::size_t ui_image_palette_bytes(const openrac_game_ui_image& image) {
    // A 32-bit image has no palette, and a description this cannot hold has none either.
    if (!readable(image) || image.bits == 32) {
        return 0;
    }

    // A 4-bit image has 16 colours, an 8-bit one 256, 4 bytes each.
    return image.bits == 4 ? 16u * 4u : 256u * 4u;
}

UiPixels decode_ui_image(
    const openrac_game_ui_image& image,
    std::span<const std::uint8_t> pixels,
    std::span<const std::uint8_t> palette
) {
    UiPixels out;

    // Too few bytes for what the description names: no image.
    if (pixels.size() < ui_image_pixel_bytes(image) || pixels.empty()
        || palette.size() < ui_image_palette_bytes(image)) {
        return out;
    }

    std::vector<std::uint8_t> rows;

    // What follows reads rows.
    if (pixels_swizzled(image)) {
        rows = pixels_in_rows(image, pixels);
        pixels = rows;
    }

    out.width = image.width;
    out.height = image.height;
    const std::size_t count = std::size_t{image.width} * image.height;

    out.rgba.resize(count * 4);

    // Each texel becomes 4 bytes of RGBA.
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* texel = out.rgba.data() + i * 4;

        // A 32-bit texel is already RGBA.
        if (image.bits == 32) {
            std::memcpy(texel, pixels.data() + i * 4, 4);
            continue;
        }

        std::uint32_t index = 0;

        // An 8-bit texel is a whole byte; a 4-bit one is half a byte, the low half first.
        if (image.bits == 8) {
            index = pixels[i];

            // The 256-colour palette is in the game's stored order unless the description says not.
            if (image.swizzled != 0) {
                index = stored_entry(index);
            }
        } else {
            const std::uint8_t pair = pixels[i / 2];

            index = (i & 1) != 0 ? pair >> 4 : pair & 0xFu;
        }

        std::memcpy(texel, palette.data() + static_cast<std::size_t>(index) * 4, 4);
    }

    return out;
}

std::uint64_t ui_image_hash(
    const openrac_game_ui_image& image,
    std::span<const std::uint8_t> pixels,
    std::span<const std::uint8_t> palette
) {
    const auto shape = std::uint64_t{image.width} << 32 | std::uint64_t{image.height} << 16
                       | std::uint64_t{image.bits} << 8 | image.swizzled;
    const std::array parts = {
        shape,
        renderer::hash_bytes(pixels.data(), pixels.size()),
        renderer::hash_bytes(palette.data(), palette.size()),
    };

    return renderer::hash_bytes(reinterpret_cast<const std::uint8_t*>(parts.data()), sizeof(parts));
}

bool UiImageCache::keep_decoded(
    std::uint64_t hash,
    const openrac_game_ui_image& image,
    std::span<const std::uint8_t> pixels,
    std::span<const std::uint8_t> palette,
    renderer::interface_run::Category category
) {
    UiPixels decoded = decode_ui_image(image, pixels, palette);

    // A shape the decoder does not read draws nothing.
    if (decoded.rgba.empty()) {
        return false;
    }

    auto rgba = std::make_shared<renderer::Rgba8Image>();

    rgba->width = decoded.width;
    rgba->height = decoded.height;
    rgba->pixels = std::move(decoded.rgba);
    // For a PCSX2-format pack's names: the indices and the palette in index order.
    std::shared_ptr<renderer::UiIndexed> indexed;

    // Only a 256-colour image keeps its indices, and only while such a pack is loaded.
    if (m_keep_indexed && !pixels_swizzled(image) && image.bits == 8
        && palette.size() == std::size_t{256} * 4) {
        indexed = indices_of(image, pixels, palette);
    }

    // An interface texture run (polaris/assets/textures/interface_run.h) notes a 256-colour image whose
    // palette is in the stored (CSM1) order: rebuilt from those bytes as an effect's texture is, it
    // is this picture, so the export can make it from the disc.
    if (renderer::interface_run::recording() && !pixels_swizzled(image) && image.bits == 8
        && image.swizzled != 0 && palette.size() == std::size_t{256} * 4) {
        renderer::interface_run::note_indexed8(
            *rgba,
            pixels,
            palette.first(std::size_t{256} * 4),
            static_cast<int>(image.width),
            static_cast<int>(image.height),
            renderer::gs::Texa{0, false, 0x80},
            category
        );
    }

    m_by_hash.emplace(hash, Kept{std::move(rgba), std::move(indexed), m_tick});

    return true;
}

bool UiImageCache::still_holds(
    const Recent& recent, std::span<const std::uint8_t> ram, const openrac_game_ui_image& image
) const {
    // Another picture, or bytes that may have moved since.
    if (recent.kept == nullptr || recent.tick != m_tick || !same_description(recent.image, image)
        || recent.ram != ram.data() || recent.handed != game_image_sources().generation()) {
        return false;
    }

    const std::size_t sample = recent.first.size();

    return std::memcmp(recent.edges.data(), recent.first.data(), sample) == 0
           && std::memcmp(recent.edges.data() + sample, recent.end.data(), sample) == 0;
}

renderer::UiImage UiImageCache::find(
    std::span<const std::uint8_t> ram,
    const openrac_game_ui_image& image,
    renderer::interface_run::Category category
) {
    Recent& recent = m_recent[recent_entry(image, m_recent.size())];

    // The same picture again.
    if (still_holds(recent, ram, image)) {
        return {recent.hash, recent.kept->image, recent.kept->indexed};
    }

    const std::size_t pixel_bytes = ui_image_pixel_bytes(image);

    // A description this cannot hold draws nothing.
    if (pixel_bytes == 0) {
        return {};
    }

    // What the game handed over at an address and may not keep there (openrac_game_image_keep:
    // an image it sends once, from a buffer it reuses), else what memory holds there now.
    const GameImageSources& sources = game_image_sources();
    // A tick reads an address's content once: keyed by the description and the image's first and
    // last 16 bytes, so a page the game rewrites between two draws of one tick (one buffer several
    // pictures go through) is read again.
    const auto edges = handed_or_held(sources, ram, image.pixels, pixel_bytes);

    // The pixels are not in memory nor handed over: nothing to draw.
    if (edges.empty()) {
        return {};
    }

    const std::size_t sample = std::min<std::size_t>(16, edges.size());
    const std::uint64_t key = tick_key(image, edges.first(sample), edges.last(sample));
    std::uint64_t hash = 0;

    // An address read earlier this tick reuses its hash; else the content is read and hashed.
    if (const auto seen = m_this_tick.find(key); seen != m_this_tick.end()) {
        hash = seen->second;
    } else {
        const auto pixels = handed_or_held(sources, ram, image.pixels, pixel_bytes);
        const std::size_t palette_bytes = ui_image_palette_bytes(image);

        // A 32-bit image reads no palette.
        const auto palette = palette_bytes != 0
                                 ? handed_or_held(sources, ram, image.palette, palette_bytes)
                                 : std::span<const std::uint8_t>{};

        // Pixels or palette not all there: nothing to draw.
        if (pixels.empty() || palette.size() != palette_bytes) {
            return {};
        }

        hash = ui_image_hash(image, pixels, palette);

        // Content seen before is already decoded; a shape the decoder does not read draws nothing.
        if (!m_by_hash.contains(hash) && !keep_decoded(hash, image, pixels, palette, category)) {
            return {};
        }

        m_this_tick.emplace(key, hash);
    }

    Kept& kept = m_by_hash.at(hash);

    kept.last_tick = m_tick;
    recent = {
        .image = image,
        .ram = ram.data(),
        .handed = sources.generation(),
        .tick = m_tick,
        .first = edges.first(sample),
        .end = edges.last(sample),
        .hash = hash,
        .kept = &kept,
    };
    std::memcpy(recent.edges.data(), recent.first.data(), sample);
    std::memcpy(recent.edges.data() + sample, recent.end.data(), sample);

    return {hash, kept.image, kept.indexed};
}

void UiImageCache::next_tick() {
    ++m_tick;
    m_this_tick.clear();
    std::erase_if(m_by_hash, [this](const auto& entry) {
        return m_tick - entry.second.last_tick > kKeepTicks;
    });
}

}  // namespace openrac::frontend
