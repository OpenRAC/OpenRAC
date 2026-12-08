// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The PCSX2 texture pack's code (pcsx2_pack.h): reading the pack's names as PCSX2 writes them
// (GSTextureReplacements.cpp), hashing a texture the same way to find its picture, reading DDS (PNG
// through the caller's loader), and the cache, sized from the device's memory, with its reader
// threads.

#include "renderer/textures/pcsx2_pack.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include "common/joining_thread.h"
#include "common/log.h"
#include "common/system_info.h"

namespace openrac::renderer::pcsx2_pack {
namespace {

namespace fs = std::filesystem;
std::unordered_map<std::string, fs::path> files;
LoadPng read_png = nullptr;

struct Crop {
    int left, top, right, bottom;
    std::uint64_t hash;
    fs::path file;
};

std::unordered_map<std::string, std::vector<Crop>> crops;
std::unordered_set<std::uint32_t> crop_formats;

// Pack names and diagnostics use UTF-8 without passing through the Windows ANSI code page.
std::string path_text(const fs::path& path) {
    const auto utf8 = path.u8string();

    return {utf8.begin(), utf8.end()};
}

std::string lowercase(std::string value) {
    // Lower each character on its own; file names are compared without case.
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    return value;
}

std::string key(std::uint64_t texture, std::uint64_t palette, std::uint32_t bits) {
    return std::format("{:x}-{:x}-{:08x}", texture, palette, bits);
}

// The key of a part of a texture that PCSX2 names by its size (`-r64x32`). A size of 0 is a side
// the draw's CLAMP leaves whole.
std::string region_key(
    std::uint64_t texture, std::uint64_t palette, std::array<int, 2> size, std::uint32_t bits
) {
    return std::format("{:x}-{:x}-r{}x{}-{:08x}", texture, palette, size[0], size[1], bits);
}

// The region sizes the pack names, with their format bits: a draw hashes its region only when
// the pack may hold a picture of that size.
std::set<std::tuple<std::uint32_t, int, int>> region_sizes;

template <class Integer>
bool hex(std::string_view part, Integer& value) {
    const auto end = part.data() + part.size();
    const auto result = std::from_chars(part.data(), end, value, 16);

    return result.ec == std::errc{} && result.ptr == end;
}

// Where a PCSX2 name keeps TEXA (documented: PCSX2's GSTextureReplacements.cpp, TextureName).
constexpr int kTa0Shift = 15;
constexpr int kAemShift = 23;
constexpr int kTa1Shift = 24;

// Whether a format takes alpha from TEXA, which PCSX2 then puts in the name: 24 and 16-bit colour.
bool takes_texa(std::uint8_t psm) {
    return psm == gs::kPsmct24 || psm == gs::kPsmct16 || psm == gs::kPsmct16s;
}

std::uint32_t texture_bits(const gs::Tex0& tex0, const gs::Texa& texa = {}) {
    std::uint32_t bits = tex0.psm | (tex0.tw << 6) | (tex0.th << 10);

    // TEXA changes the colours of these formats, so the same texels make another picture.
    if (takes_texa(tex0.psm)) {
        bits |= (std::uint32_t{texa.ta0} << kTa0Shift) | (std::uint32_t{texa.aem} << kAemShift)
                | (std::uint32_t{texa.ta1} << kTa1Shift);
    }

    return bits;
}

// The formats PCSX2 names that the port hashes the same way: colour and indexed textures.
bool named_format(std::uint8_t psm) {
    // The formats a game texture comes in; PCSX2 hashes depth formats too, which no game samples.
    switch (psm) {
        case gs::kPsmct32:
        case gs::kPsmct24:
        case gs::kPsmct16:
        case gs::kPsmct16s:
        case gs::kPsmt8:
        case gs::kPsmt8h:
        case gs::kPsmt4:
        case gs::kPsmt4hl:
        case gs::kPsmt4hh:
            return true;
        default:  // depth formats, which the games do not sample
            return false;
    }
}

// Old names carry the region's corners: X's min and max (exclusive) in the low word, Y's in the
// high word, 16 bits each (documented: PCSX2's SourceRegion).
constexpr int kMinXShift = 0;
constexpr int kMaxXShift = 16;
constexpr int kMinYShift = 32;
constexpr int kMaxYShift = 48;

// Adds an old region name of an 8-bit texture as a crop, which the pool composes into an atlas
// even past TW and TH (replace_crops).
void add_crop(
    std::uint64_t area,
    std::uint64_t texture,
    std::uint64_t palette,
    std::uint32_t bits,
    const fs::path& path
) {
    const auto side = [area](int shift) {
        return static_cast<int>((area >> shift) & 0xffff);
    };
    Crop crop{
        side(kMinXShift), side(kMinYShift), side(kMaxXShift), side(kMaxYShift), texture, path
    };
    const auto tw = (bits >> 6) & 15u;
    const auto th = (bits >> 10) & 15u;

    // A side the region leaves whole is the texture's.
    if (crop.left == 0 && crop.right == 0) {
        crop.right = 1 << tw;
    }

    // The same for the rows.
    if (crop.top == 0 && crop.bottom == 0) {
        crop.bottom = 1 << th;
    }

    // A crop that is empty, or past the GS's largest texture, is no picture a draw can use.
    if (crop.right > crop.left && crop.bottom > crop.top && crop.right <= kMaxTextureSide
        && crop.bottom <= kMaxTextureSide) {
        crops[key(0, palette, bits)].push_back(std::move(crop));
        crop_formats.insert(bits);
    }
}

// A `64x32` region part: its width and height.
std::optional<std::array<int, 2>> region_size(std::string_view part) {
    const auto x = part.find('x');
    std::array<int, 2> size{};

    // Both sides are whole decimal numbers, as PCSX2 writes them.
    if (x == std::string_view::npos
        || std::from_chars(part.data(), part.data() + x, size[0]).ptr != part.data() + x
        || std::from_chars(part.data() + x + 1, part.data() + part.size(), size[1]).ptr
               != part.data() + part.size()) {
        return std::nullopt;
    }

    return size;
}

// The key of a pack file's name, or nothing for a name no texture is looked up by: a crop (kept
// in `crops` instead) or another file. PCSX2's forms (GSTextureReplacements.cpp):
// `tex-bits`, `tex-pal-bits`, with `-rWxH-` (a region's size) or `-r<corners>-` (old) before bits.
std::optional<std::string> parse_key(std::string_view name, const fs::path& path) {
    // Split on dashes: two to four parts.
    std::array<std::string_view, 4> parts{};
    std::size_t count = 0;

    // Each pass takes the text up to the next dash, or to the end of the name.
    for (std::size_t from = 0; from <= name.size();) {
        const auto dash = std::min(name.find('-', from), name.size());

        // A fifth part makes another kind of file (a `-mip1` level, say).
        if (count == parts.size()) {
            return {};
        }

        parts[count++] = name.substr(from, dash - from);
        from = dash + 1;
    }

    std::uint64_t texture = 0;
    std::uint64_t palette = 0;
    std::uint32_t bits = 0;
    const std::string_view last = parts[count - 1];

    // The last part is the format bits, eight hex digits; the first is the texture's hash.
    if (count < 2 || last.size() != 8 || !hex(last, bits) || !hex(parts[0], texture)) {
        return {};
    }

    // Older packs recorded TCC in bit 14. Modern PCSX2 ignores it.
    bits &= ~0x4000u;

    // The region is the part before the bits that starts with `r`; a palette hash never does.
    const bool has_region = count >= 3 && parts[count - 2].starts_with('r');
    const std::size_t palette_parts = count - 2 - (has_region ? 1 : 0);

    // At most one palette hash, between the texture's hash and the region.
    if (palette_parts > 1 || (palette_parts == 1 && !hex(parts[1], palette))) {
        return {};
    }

    // A whole texture's name.
    if (!has_region) {
        return key(texture, palette, bits);
    }

    const std::string_view region = parts[count - 2].substr(1);
    std::array<int, 2> size{};
    std::uint64_t area = 0;

    // Size names are what PCSX2 writes now; corner names come from older versions.
    if (const auto found = region_size(region)) {
        size = *found;
    } else if (hex(region, area) && area != 0) {
        // An old 8-bit name is a crop, which the pool composes past TW and TH too.
        if ((bits & 63u) == gs::kPsmt8) {
            add_crop(area, texture, palette, bits, path);
            return {};
        }

        // PCSX2 reads any other old name by its region's size alone, so this does too.
        const auto side = [area](int shift) {
            return static_cast<int>((area >> shift) & 0xffff);
        };
        size = {side(kMaxXShift) - side(kMinXShift), side(kMaxYShift) - side(kMinYShift)};
    } else {
        return {};
    }

    region_sizes.emplace(bits, size[0], size[1]);

    return region_key(texture, palette, size, bits);
}

// A GS block's size in texels, for the formats PCSX2 hashes block by block (documented: PCSX2's
// GSLocalMemory.cpp, psm_t::bs).
constexpr std::array<int, 2> kBlock32{8, 8};
constexpr std::array<int, 2> kBlock8{16, 16};
constexpr std::array<int, 2> kBlock4{32, 16};

// A GS block is 256 bytes.
constexpr std::size_t kBlockBytes = 256;

// Where each texel of a block lies in the block's memory, for a format of `bits` per texel and
// `block` size: entry `unit` is the texel (y * width + x) stored there. `width_units` is a page's
// width in 64-texel units, which the swizzle needs to find block 0.
std::vector<std::uint16_t> block_order(
    std::uint8_t psm, std::array<int, 2> block, int bits, std::uint32_t width_units
) {
    std::vector<std::uint16_t> order(kBlockBytes * 8 / static_cast<std::size_t>(bits));
    const int nibbles = bits / 4;

    // Every texel of block 0, found where the swizzle puts it in memory.
    for (int y = 0; y < block[1]; ++y) {
        // Across the block's row.
        for (int x = 0; x < block[0]; ++x) {
            const auto unit = swizzle::nibble_address(psm, x, y, 0, width_units) / nibbles;

            order[unit] = static_cast<std::uint16_t>(y * block[0] + x);
        }
    }

    return order;
}

// The 4-bit index of texel `n` of a raster that packs two a byte, the first in the low nibble.
std::uint8_t nibble(std::span<const std::uint8_t> raster, std::size_t n) {
    const std::uint8_t pair = raster[n / 2];

    return static_cast<std::uint8_t>((n & 1) != 0 ? pair >> 4 : pair & 0x0F);
}

// 16-bit colour fields: five bits each for red, green and blue, then the alpha bit (documented).
constexpr std::uint32_t kField5 = 0x1F;
constexpr int kGreenShift = 5;
constexpr int kBlueShift = 10;
constexpr std::uint32_t kAlphaBit16 = 0x8000;

// A colour texel as PCSX2 expands it before it hashes it (GSBlock.h, Expand24to32 and
// Expand16to32): RGBA8 with TEXA's alpha. `n` counts texels in raster order.
std::array<std::uint8_t, 4> expanded_colour(
    std::span<const std::uint8_t> raster, std::uint8_t psm, const gs::Texa& texa, std::size_t n
) {
    // 32-bit texels are hashed as they are.
    if (psm == gs::kPsmct32) {
        return {raster[n * 4], raster[n * 4 + 1], raster[n * 4 + 2], raster[n * 4 + 3]};
    }

    // 24-bit texels take TA0, or no alpha when AEM is set and the texel is black.
    if (psm == gs::kPsmct24) {
        const std::array<std::uint8_t, 4> rgb{
            raster[n * 3], raster[n * 3 + 1], raster[n * 3 + 2], 0
        };
        const bool black = rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0;

        return {rgb[0], rgb[1], rgb[2], texa.aem && black ? std::uint8_t{0} : texa.ta0};
    }

    // 16-bit texels widen each field to its top bits; the alpha bit picks TA1 or TA0, and AEM
    // clears it for a texel that is all zero.
    const std::uint32_t c = raster[n * 2] | (std::uint32_t{raster[n * 2 + 1]} << 8);

    const auto field = [c](int shift) {
        return static_cast<std::uint8_t>(((c >> shift) & kField5) << 3);
    };
    const std::uint8_t alpha = (c & kAlphaBit16) != 0 ? texa.ta1 : texa.ta0;

    return {
        field(0),
        field(kGreenShift),
        field(kBlueShift),
        texa.aem && c == 0 ? std::uint8_t{0} : alpha
    };
}

// PCSX2's hash of the texels a whole-block texture covers: its GS blocks in raster block order,
// each 256 bytes as memory holds them (GSTextureCache.cpp, HashTextureLevel). `rows` may pass
// the region's bottom to the next whole block, as PCSX2 reads it.
std::optional<std::uint64_t> block_hash(
    std::span<const std::uint8_t> raster, std::uint8_t psm, int width, int columns, int rows
) {
    const bool four = psm == gs::kPsmt4;
    const bool eight = psm == gs::kPsmt8;
    const std::array<int, 2> block = four ? kBlock4 : eight ? kBlock8 : kBlock32;
    static const auto order32 = block_order(gs::kPsmct32, kBlock32, 32, 1);
    static const auto order8 = block_order(gs::kPsmt8, kBlock8, 8, 2);
    static const auto order4 = block_order(gs::kPsmt4, kBlock4, 4, 2);
    const auto& order = four ? order4 : eight ? order8 : order32;
    const std::size_t bytes_per_unit = four || eight ? 1 : 4;
    const int bits = four ? 4 : eight ? 8 : 32;

    const std::size_t height =
        raster.size() * 8 / static_cast<std::size_t>(bits) / static_cast<std::size_t>(width);

    // The region's last block row may pass the texels read: then nothing hashes as PCSX2's.
    if (static_cast<std::size_t>(rows) > height) {
        return std::nullopt;
    }

    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    std::array<std::uint8_t, kBlockBytes> bytes{};

    // Blocks in raster order, a row of blocks at a time, as PCSX2 walks them.
    for (int by = 0; by < rows; by += block[1]) {
        // Across the row of blocks.
        for (int bx = 0; bx < columns; bx += block[0]) {
            bytes.fill(0);

            // Each unit of the block's memory takes its texel's bits.
            for (std::size_t unit = 0; unit < order.size(); ++unit) {
                const int x = bx + order[unit] % block[0];
                const int y = by + order[unit] / block[0];

                const auto n = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                               + static_cast<std::size_t>(x);

                // 4-bit units fill a byte two at a time, the even one in the low nibble.
                if (four) {
                    bytes[unit / 2] |=
                        static_cast<std::uint8_t>(nibble(raster, n) << ((unit & 1) * 4));
                } else {
                    std::memcpy(
                        bytes.data() + unit * bytes_per_unit,
                        raster.data() + n * bytes_per_unit,
                        bytes_per_unit
                    );
                }
            }

            XXH3_64bits_update(&state, bytes.data(), bytes.size());
        }
    }

    return XXH3_64bits_digest(&state);
}

// The size of a GS block of `psm` in texels, for the formats PCSX2 can hash block by block, else
// nothing: their blocks hold other bits than the texture's (GSTextureCache.cpp, psm_t::fmsk).
std::optional<std::array<int, 2>> whole_block(std::uint8_t psm) {
    // Only formats whose block bytes are all texture bits are hashed block by block.
    switch (psm) {
        case gs::kPsmct32:
            return kBlock32;
        case gs::kPsmt8:
            return kBlock8;
        case gs::kPsmt4:
            return kBlock4;
        default:  // 24 and 16-bit colours and the high-bit indices are expanded first
            return std::nullopt;
    }
}

// PCSX2's hash of the texels of `tex0` in `region` (GSTextureCache.cpp, HashTextureLevel): whole
// GS blocks where it reads them so, else the texels row by row, indices as bytes and colours as
// RGBA8. `raster` is the texture's, rows of tex0.width() texels. Nothing when it lacks a texel.
std::optional<std::uint64_t> texture_hash(
    std::span<const std::uint8_t> raster,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    const Region& region
) {
    const int width = tex0.width();
    const int left = region.has_x ? region.left : 0;
    const int top = region.has_y ? region.top : 0;
    const int right = region.has_x ? region.right : width;
    const int bottom = region.has_y ? region.bottom : tex0.height();
    const int columns = right - left;
    const int rows = bottom - top;
    const auto block = whole_block(tex0.psm);

    // PCSX2 hashes whole blocks unless the texture is smaller than one, or a region moves it.
    if (block && columns >= (*block)[0] && rows >= (*block)[1] && !region.has_x && top == 0) {
        const int block_rows = (rows + (*block)[1] - 1) / (*block)[1] * (*block)[1];

        return block_hash(raster, tex0.psm, width, columns, block_rows);
    }

    const int bits = raster_bits(tex0.psm);
    const std::size_t texels = raster.size() * 8 / static_cast<std::size_t>(bits);

    // A raster that lacks a texel of the rectangle cannot give PCSX2's hash.
    if (right > width
        || static_cast<std::size_t>(bottom) * static_cast<std::size_t>(width) > texels) {
        return std::nullopt;
    }

    const bool indexed = palette_entries(tex0.psm) != 0;
    std::vector<std::uint8_t> row;
    XXH3_state_t state;

    // A row holds four bytes a texel at most (RGBA8).
    row.reserve(static_cast<std::size_t>(columns) * 4);
    XXH3_64bits_reset(&state);

    // Row by row, as PCSX2 hashes the texels it expanded.
    for (int y = top; y < bottom; ++y) {
        row.clear();

        // Each texel of the row, as one index byte or four colour bytes.
        for (int x = left; x < right; ++x) {
            const auto n = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                           + static_cast<std::size_t>(x);

            // Indices are one byte each, colours four (expanded_colour).
            if (indexed) {
                row.push_back(bits == 4 ? nibble(raster, n) : raster[n]);
            } else {
                const auto colour = expanded_colour(raster, tex0.psm, texa, n);

                row.insert(row.end(), colour.begin(), colour.end());
            }
        }

        XXH3_64bits_update(&state, row.data(), row.size());
    }

    return XXH3_64bits_digest(&state);
}

// Whether the GPU takes BC1 to BC3 blocks (take_blocks).
std::atomic<bool> blocks_taken{false};

// Doubles the alpha of `picture`, clamped at 255 (AlphaScale::Full): the pack's pictures keep the
// GS scale, where 0x80 is opaque.
void double_alpha(Rgba8Image& picture) {
    // The alpha byte is the fourth of each texel.
    for (std::size_t a = 3; a < picture.pixels.size(); a += 4) {
        picture.pixels[a] = static_cast<std::uint8_t>(std::min(255, picture.pixels[a] * 2));
    }
}

// Whether a DDS without mip levels was seen since configure(), for one log line.
std::atomic<bool> told_one_level{false};

// A DDS kept as its blocks, when its alpha fits them at `alpha`, with or without mip levels: a
// texture the game uploads or a 2D image draws one level anyway. A level texture that needs a
// chain gets texels instead (find_indexed8).
std::optional<Picture> dds_blocks(const fs::path& path, AlphaScale alpha) {
    auto blocks = read_dds_blocks(path);

    // A file that cannot be read as DDS blocks gives nothing, and the caller decodes it another
    // way.
    if (!blocks) {
        return std::nullopt;
    }

    // Packs made without mip levels cost a decode for every level texture: the log says so once.
    if (blocks->levels.size() == 1 && !told_one_level.exchange(true, std::memory_order_relaxed)) {
        log::info(
            "PCSX2 texture pack: DDS files without mip levels; level textures are decoded to RGBA8"
        );
    }

    // At GS scale the blocks are kept as they are; at full scale only when their alpha could be
    // doubled.
    if (alpha != AlphaScale::Full || double_block_alpha(*blocks)) {
        return Picture{nullptr, std::make_shared<const CompressedImage>(std::move(*blocks))};
    }

    auto image = decode_blocks(*blocks);

    // The blocks were left as the file has them: the decoded texels take the doubled alpha.
    if (alpha == AlphaScale::Full) {
        double_alpha(image);
    }

    return Picture{std::make_shared<const Rgba8Image>(std::move(image)), nullptr};
}

// Pictures read from storage since configure(), for a capture (cache_stats).
std::atomic<std::uint64_t> pictures_read{0};

// The picture in `path` at `alpha`: blocks (dds_blocks) when the GPU takes them, else RGBA8.
Picture load(const fs::path& path, AlphaScale alpha) {
    pictures_read.fetch_add(1, std::memory_order_relaxed);
    const bool dds = lowercase(path_text(path.extension())) == ".dds";

    // With blocks wanted, a DDS is kept as its blocks when it can be.
    if (dds && blocks_taken.load(std::memory_order_relaxed)) {
        // Blocks that do not fit fall through to the RGBA8 read below.
        if (auto picture = dds_blocks(path, alpha)) {
            return *picture;
        }
    }

    auto image = dds ? load_dds(path) : read_png ? read_png(path) : std::nullopt;

    // A file that could not be read, or has no texels, gives an empty picture.
    if (!image || image->pixels.empty()) {
        return {};
    }

    // The file's alpha is GS scale (0x80 opaque); a full-scale caller wants it doubled.
    if (alpha == AlphaScale::Full) {
        double_alpha(*image);
    }

    return {std::make_shared<const Rgba8Image>(std::move(*image)), nullptr};
}

// The bytes a picture holds in the cache: its texels and its blocks.
std::size_t picture_bytes(const Picture& picture) {
    return (picture.image != nullptr ? picture.image->pixels.size() : 0)
           + (picture.blocks != nullptr ? picture.blocks->bytes() : 0);
}

// Pictures already read, so that one is not read twice. Blocks take a quarter to an eighth of the
// texels' bytes, so many more pictures fit when the GPU takes them. The limit follows the
// device's memory (cache_limit_for): the floor, and what is kept for the system and the game.
#if defined(__ANDROID__)
constexpr std::uint64_t kCacheBytes = std::uint64_t{256} << 20;
constexpr std::uint64_t kKeptForTheRest = std::uint64_t{3} << 30;
#else
constexpr std::uint64_t kCacheBytes = std::uint64_t{512} << 20;
constexpr std::uint64_t kKeptForTheRest = std::uint64_t{4} << 30;
#endif

// The cache's limit, as ARMSX2 sets it on Android: the device's memory less what the system and
// the rest of the game need, at most half of it, at least the floor. A small share (a sixteenth)
// let big packs be read from storage again and again. Precaching fills the same limit.
std::size_t cache_limit_for() {
    const std::uint64_t memory = system_info::memory_bytes();
    const std::uint64_t left = memory > kKeptForTheRest ? memory - kKeptForTheRest : 0;

    return static_cast<std::size_t>(std::max(std::min(left, memory / 2), kCacheBytes));
}

// Whether the cache dropped a picture for room since configure(), for one log line. Under
// cache_lock.
bool told_full = false;

struct CachedPicture {
    Picture picture;
    std::size_t bytes = 0;
    std::uint64_t used = 0;
    bool held = false;  // found with Hold::UntilReleased: not dropped for room until release_held()
};

std::mutex cache_lock;
std::unordered_map<std::string, CachedPicture> cached_pictures;
std::size_t cached_bytes = 0;
std::uint64_t cached_uses = 0;
std::size_t cache_limit = static_cast<std::size_t>(kCacheBytes);
// Bumped by configure(): a picture read for an older pack is not kept.
std::uint64_t pack_generation = 0;
std::atomic<bool> async_loading{true};
std::atomic<bool> precaching{false};

std::string cache_key(const fs::path& path, AlphaScale alpha) {
    return path_text(path) + (alpha == AlphaScale::Full ? "\x1f" : "\x1e");
}

// Drops the least recently used pictures not held until `bytes` more fit the limit, or only held
// ones are left. Called with cache_lock held.
void make_room(std::size_t bytes) {
    // Drop one picture per pass until the new one fits.
    while (cached_bytes + bytes > cache_limit) {
        auto oldest = cached_pictures.end();

        // Find the least recently used picture that no loading level holds.
        for (auto it = cached_pictures.begin(); it != cached_pictures.end(); ++it) {
            // A held picture is skipped; of the rest, the one used longest ago wins.
            if (!it->second.held
                && (oldest == cached_pictures.end() || it->second.used < oldest->second.used)) {
                oldest = it;
            }
        }

        // Every picture left is held by a level that is loading: the cache goes past its limit
        // until release_held(), as the level keeps them all anyway.
        if (oldest == cached_pictures.end()) {
            return;
        }

        // The warning is logged once per pack.
        if (!told_full) {
            told_full = true;
            log::warn(
                "PCSX2 texture pack: the cache is full at {} MB and reads pictures again; a DDS "
                "(BC) pack takes 4 to 8 times less memory",
                cache_limit >> 20
            );
        }

        cached_bytes -= oldest->second.bytes;
        cached_pictures.erase(oldest);
    }
}

// Read from the cache or load and cache the picture; `hold` keeps it there until release_held().
Picture read_cached(const fs::path& path, AlphaScale alpha, Hold hold = Hold::No) {
    const std::string key = cache_key(path, alpha);
    const bool held = hold == Hold::UntilReleased;
    std::uint64_t generation = 0;

    {
        const std::lock_guard guard(cache_lock);

        // A cached picture is marked used now, and held when this caller holds it.
        if (const auto found = cached_pictures.find(key); found != cached_pictures.end()) {
            found->second.used = ++cached_uses;
            found->second.held = found->second.held || held;
            return found->second.picture;
        }

        generation = pack_generation;
    }
    auto picture = load(path, alpha);

    // A file that cannot be read is not cached.
    if (!picture) {
        return {};
    }

    const std::size_t bytes = picture_bytes(picture);
    const std::lock_guard guard(cache_lock);

    // Too big for the cache, or read for a pack (or block support) that has changed since.
    if ((bytes > cache_limit && !held) || generation != pack_generation) {
        return picture;
    }

    make_room(bytes);
    const auto [found, added] =
        cached_pictures.try_emplace(key, CachedPicture{picture, bytes, ++cached_uses, held});

    // Only a new entry adds to the total; another reader may have cached the same picture first.
    if (added) {
        cached_bytes += bytes;
    }

    return found->second.picture;
}

Picture cached_only(const std::string& key) {
    const std::lock_guard guard(cache_lock);

    // A cached picture is marked used now.
    if (const auto found = cached_pictures.find(key); found != cached_pictures.end()) {
        found->second.used = ++cached_uses;
        return found->second.picture;
    }

    return {};
}

// The RGBA8 texels of a picture from `path` at `alpha`, for the callers that change texels on the
// CPU (replace()). Blocks are decoded once, and the cache keeps the texels in their place: such a
// texture is drawn from texels, so holding both would only cost memory.
std::shared_ptr<const Rgba8Image> texels(
    const fs::path& path, AlphaScale alpha, const Picture& picture
) {
    // Texels the picture already has, or no blocks to decode, are given back as they are.
    if (picture.image != nullptr || picture.blocks == nullptr) {
        return picture.image;
    }

    auto image = std::make_shared<const Rgba8Image>(decode_blocks(*picture.blocks));
    const std::lock_guard guard(cache_lock);
    const auto found = cached_pictures.find(cache_key(path, alpha));

    // Kept only in place of the same blocks: the cache may have dropped or replaced them meanwhile.
    if (found == cached_pictures.end() || found->second.picture.blocks != picture.blocks) {
        return image;
    }

    cached_bytes -= found->second.bytes;
    found->second.picture = {image, nullptr};
    found->second.bytes = image->pixels.size();
    cached_bytes += found->second.bytes;

    return image;
}

// Reads pictures on its own thread: the ones the game asked for first, then (when precaching) the
// whole pack, smallest files first, until the cache is full.
class Loader {
public:
    ~Loader() { stop(); }

    // The picture is not read yet: it is queued, and `pending` says the caller should ask again
    // once ready_version() changes.
    Picture get(const fs::path& path, AlphaScale alpha, bool& pending) {
        const std::string key = cache_key(path, alpha);

        // A picture already cached needs no read.
        if (auto found = cached_only(key)) {
            return found;
        }

        {
            const std::lock_guard guard(m_lock);

            // A picture that failed once is not read again.
            if (m_failed.contains(key)) {
                return {};
            }

            // Queue a picture once, however many textures ask for it.
            if (m_wanted.insert(key).second) {
                m_urgent.push_back({path, alpha, key});
            }

            start();
        }
        m_wake.notify_one();
        pending = true;

        return {};
    }

    void precache(std::vector<fs::path> list) {
        {
            const std::lock_guard guard(m_lock);
            m_ahead = std::move(list);
            m_next = 0;
            start();
        }
        m_wake.notify_one();
    }

    // Forgets what is queued and failed: a new pack.
    void reset() {
        const std::lock_guard guard(m_lock);

        m_urgent.clear();
        m_wanted.clear();
        m_failed.clear();
        m_ahead.clear();
        m_next = 0;
    }

    // Ends the threads, each of which finishes the picture it reads first.
    void stop() {
        {
            const std::lock_guard guard(m_lock);
            m_stop = true;
        }
        m_wake.notify_all();

        // Wait for each reader to finish its picture.
        for (JoiningThread& thread : m_threads) {
            thread.join();
        }
    }

    std::uint64_t version() const { return m_version.load(std::memory_order_relaxed); }

    // The pictures waiting to be read for a texture.
    std::size_t queued() {
        const std::lock_guard guard(m_lock);

        return m_urgent.size();
    }

private:
    struct Job {
        fs::path path;
        AlphaScale alpha;
        std::string key;
    };

    void start() {
        // Several readers: a picture waits less behind a big one, and storage reads overlap.
        if (!m_started) {
            m_started = true;

            // The readers start on the first request, not before.
            for (unsigned n = 0; n < kReaders; ++n) {
                m_threads.emplace_back([this] { run(); });
            }
        }
    }

    void run() {
        // Each reader takes one job per pass, and returns once stop() is called.
        for (;;) {
            Job job;
            bool urgent = false;

            {
                std::unique_lock guard(m_lock);
                m_wake.wait(guard, [&] {
                    return m_stop || !m_urgent.empty() || (precaching && m_next < m_ahead.size());
                });

                // stop() ends the reader here, after the picture it was reading.
                if (m_stop) {
                    return;
                }

                // The pictures the game waits for come before the precache list.
                if (!m_urgent.empty()) {
                    job = std::move(m_urgent.front());
                    m_urgent.pop_front();
                    urgent = true;
                } else {
                    job = {m_ahead[m_next++], AlphaScale::Gs, {}};
                    job.key = cache_key(job.path, job.alpha);
                }
            }

            // Precaching stops once the cache is nearly full; the rest of its list is dropped.
            if (!urgent && !room_left()) {
                const std::lock_guard guard(m_lock);

                m_next = m_ahead.size();
                continue;
            }

            const bool ok = static_cast<bool>(cached_only(job.key))
                            || static_cast<bool>(read_cached(job.path, job.alpha));
            const std::lock_guard guard(m_lock);

            // A picture that could not be read is remembered so it is not asked for again.
            if (!ok) {
                m_failed.insert(job.key);
            }

            // A picture a texture waits for: its conversion is made again. Once the queue is
            // empty, or at most every 50 ms, so that a burst of pictures does not have every
            // waiting texture made again for each one.
            const auto now = std::chrono::steady_clock::now();

            m_dirty = m_wanted.erase(job.key) != 0 || m_dirty;

            // Bump the version when a waited-for picture arrived, at most every 50 ms during a
            // burst.
            if (m_dirty
                && (m_urgent.empty() || now - m_last_bump >= std::chrono::milliseconds(50))) {
                m_version.fetch_add(1, std::memory_order_relaxed);
                m_last_bump = now;
                m_dirty = false;
            }
        }
    }

    static bool room_left() {
        const std::lock_guard guard(cache_lock);

        return cached_bytes + (std::size_t{16} << 20) <= cache_limit;
    }

    std::mutex m_lock;
    std::condition_variable m_wake;
    std::deque<Job> m_urgent;
    std::set<std::string> m_wanted;
    std::set<std::string> m_failed;
    std::vector<fs::path> m_ahead;
    std::size_t m_next = 0;
    std::atomic<std::uint64_t> m_version{0};
    bool m_dirty = false;
    std::chrono::steady_clock::time_point m_last_bump{};
    // Threads reading pictures: storage and decoding overlap, without crowding the game's cores.
    static constexpr unsigned kReaders = 3;
    bool m_started = false;
    bool m_stop = false;
    std::vector<JoiningThread> m_threads;
};

Loader loader;

// A picture for a texture: read now, or (with `pending`, when loading in the background is on)
// queued, and empty until it is ready.
Picture picture_for(const fs::path& path, AlphaScale alpha, bool* pending, Hold hold = Hold::No) {
    // A caller that can wait gets the picture from the background readers when they are on.
    if (pending != nullptr && async_loading) {
        return loader.get(path, alpha, *pending);
    }

    return read_cached(path, alpha, hold);
}

const std::vector<Crop>* crops_for(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    // Cropped replacements exist only for 8-bit indexed textures with a full 256-colour palette.
    if (tex0.psm != gs::kPsmt8 || palette.size() != 256) {
        return nullptr;
    }

    const auto found =
        crops.find(key(0, XXH3_64bits(palette.data(), palette.size_bytes()), texture_bits(tex0)));

    return found != crops.end() ? &found->second : nullptr;
}

// Atlases already composed, by what they were made from: a texture the game uploads again (or
// that was let go while unused and comes back) is not composed again. A few at most: each can
// be tens of MB.
constexpr std::size_t kAtlasesKept = 4;

// An atlas's largest side, and the most texels it may hold (64 MB of RGBA8).
constexpr int kMaxAtlasSide = 8192;
constexpr std::size_t kMaxAtlasTexels = std::size_t{16} * 1024 * 1024;

struct ComposedAtlas {
    std::uint64_t key = 0;
    std::shared_ptr<const Rgba8Image> image;
    std::uint64_t used = 0;
};

std::mutex atlas_lock;
std::vector<ComposedAtlas> composed_atlases;
std::uint64_t atlas_uses = 0;
std::uint64_t atlas_generation = 0;

std::shared_ptr<const Rgba8Image> composed_atlas(std::uint64_t key) {
    const std::lock_guard guard(atlas_lock);

    // Look for an atlas composed earlier from the same inputs.
    for (auto& atlas : composed_atlases) {
        // A match is marked used now, so the oldest atlas is the one dropped.
        if (atlas.key == key) {
            atlas.used = ++atlas_uses;
            return atlas.image;
        }
    }

    return nullptr;
}

void keep_atlas(
    std::uint64_t key, std::uint64_t generation, std::shared_ptr<const Rgba8Image> image
) {
    const std::lock_guard guard(atlas_lock);

    // An atlas composed for a pack that has changed since is not kept.
    if (generation != atlas_generation) {
        return;
    }

    // Make room by dropping the least recently used atlas.
    if (composed_atlases.size() >= kAtlasesKept) {
        composed_atlases.erase(
            std::ranges::min_element(composed_atlases, {}, &ComposedAtlas::used)
        );
    }

    composed_atlases.push_back({key, std::move(image), ++atlas_uses});
}

void forget_atlases() {
    const std::lock_guard guard(atlas_lock);

    composed_atlases.clear();
    ++atlas_generation;
}

// Copies `picture` scaled (nearest) into `atlas`'s `width` x `height` texels at `x`, `y`. The
// source column of each texel is worked out once for the whole rectangle.
void blit_scaled(
    Rgba8Image& atlas, int x, int y, int width, int height, const Rgba8Image& picture
) {
    std::vector<int> columns(static_cast<std::size_t>(width));

    // Work out the source column of each destination column once.
    for (int i = 0; i < width; ++i) {
        columns[i] = static_cast<int>(std::int64_t{i} * picture.width / width);
    }

    // Copy each destination row from its nearest source row.
    for (int row = 0; row < height; ++row) {
        const int from = static_cast<int>(std::int64_t{row} * picture.height / height);

        const std::uint8_t* in =
            picture.pixels.data() + static_cast<std::size_t>(from) * picture.width * 4;
        std::uint8_t* out =
            atlas.pixels.data()
            + (static_cast<std::size_t>(y + row) * atlas.width + static_cast<std::size_t>(x)) * 4;

        // Copy each texel from its source column.
        for (int i = 0; i < width; ++i) {
            std::memcpy(
                out + static_cast<std::size_t>(i) * 4,
                in + static_cast<std::size_t>(columns[i]) * 4,
                4
            );
        }
    }
}

// The launcher reads these log lines to tell the player why a pack changes nothing.
std::atomic<bool> told_first_use{false};

void note_use() {
    // Log the first replacement once per pack.
    if (!told_first_use.exchange(true, std::memory_order_relaxed)) {
        log::info("PCSX2 texture pack: first texture replaced");
    }
}

}  // namespace

void configure(const fs::path& replacements, LoadPng load_png) {
    read_png = load_png;
    loader.reset();
    {
        // Clear the cache before clearing the files and crops, so that any cached pictures are not
        // kept around after the pack is cleared.
        const std::lock_guard guard(cache_lock);
        cached_pictures.clear();
        cached_bytes = 0;
        ++pack_generation;
        cache_limit = cache_limit_for();
        told_full = false;
    }
    forget_atlases();
    told_one_level = false;
    pictures_read = 0;
    files.clear();
    crops.clear();
    crop_formats.clear();
    region_sizes.clear();
    told_first_use = false;

    // No folder configured means no pack.
    if (replacements.empty()) {
        return;
    }

    std::error_code error;

    // A folder that cannot be read leaves the pack empty, with a warning.
    if (!fs::is_directory(replacements, error)) {
        log::warn("PCSX2 texture pack {}: the folder cannot be read", path_text(replacements));
        return;
    }

    // Walk the whole folder tree, skipping what cannot be read.
    for (fs::recursive_directory_iterator
             it(replacements, fs::directory_options::skip_permission_denied, error),
         end;
         it != end;
         it.increment(error)) {
        const auto& path = it->path();
        const auto ext = lowercase(path_text(path.extension()));

        // Only regular .dds and .png files can be replacements.
        if ((ext != ".dds" && ext != ".png") || !it->is_regular_file(error)) {
            continue;
        }

        // A name that parses as a PCSX2 key is a replacement; other files are ignored.
        if (auto name = parse_key(path_text(path.stem()), path)) {
            auto [found, inserted] = files.try_emplace(*name, path);

            // Two files for the same key: the first by path wins, so the choice does not depend on
            // the walk.
            if (!inserted && path < found->second) {
                found->second = path;
            }
        }
    }

    // Precache the whole pack in the background when asked and when loading is in the background.
    if (precaching && async_loading && !files.empty()) {
        // Smallest files first: most pictures fit the cache that way.
        std::vector<std::pair<std::uintmax_t, fs::path>> sized;

        sized.reserve(files.size());

        // Pair each file with its size; one whose size cannot be read sorts last.
        for (const auto& [name, file] : files) {
            std::error_code ignored;

            sized.emplace_back(fs::file_size(file, ignored), file);
        }

        std::ranges::sort(sized);
        std::vector<fs::path> list;

        list.reserve(sized.size());

        // Keep only the paths, in that order.
        for (auto& [size, file] : sized) {
            list.push_back(std::move(file));
        }

        loader.precache(std::move(list));
    }

    std::size_t crop_count = 0;

    // Order each group's crops and count them.
    for (auto& [group, entries] : crops) {
        // Shared one-texel margins belong to the next cell, where that cell starts.
        std::ranges::sort(entries, {}, [](const Crop& crop) {
            return std::tie(crop.top, crop.left, crop.file);
        });
        crop_count += entries.size();
    }

    // Log the pack's size only when it has anything in it.
    if (!files.empty() || crop_count) {
        log::info(
            "PCSX2 texture pack {}: {} indexed replacements, {} cropped",
            path_text(replacements),
            files.size(),
            crop_count
        );
    } else {
        log::warn("PCSX2 texture pack {}: no pictures it can use", path_text(replacements));
    }
}

void set_loading(bool in_background, bool precache) {
    async_loading = in_background;
    precaching = precache;
}

void take_blocks(bool s3tc) {
    // The same as before: what the cache holds is still the right kind.
    if (blocks_taken.exchange(s3tc, std::memory_order_relaxed) == s3tc) {
        return;
    }

    // Pictures read for the other kind are read again; one being read now is not kept (generation).
    const std::lock_guard guard(cache_lock);

    cached_pictures.clear();
    cached_bytes = 0;
    ++pack_generation;
}

std::uint64_t ready_version() {
    return loader.version();
}

CacheStats cache_stats() {
    CacheStats stats;

    stats.queued = loader.queued();
    stats.read = pictures_read.load(std::memory_order_relaxed);
    const std::lock_guard guard(cache_lock);

    stats.bytes = cached_bytes;
    stats.limit = cache_limit;
    stats.pictures = cached_pictures.size();

    return stats;
}

bool enabled() {
    return !files.empty() || !crops.empty();
}

namespace {

// Where the pack's picture of a texture (or of `region` of it) is: its file, or nothing when the
// pack has none.
const fs::path* file_for(
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region = {}
) {
    // PCSX2 names textures up to 1024 texels a side (2^10). An indexed one takes its palette's
    // hash, a colour one none.
    if (files.empty() || tex0.tw > 10 || tex0.th > 10 || !named_format(tex0.psm)
        || palette.size() != static_cast<std::size_t>(palette_entries(tex0.psm))
        || raster.size() != image_bytes(tex0.psm, tex0.width(), tex0.height())) {
        return nullptr;
    }

    const auto hash = texture_hash(raster, tex0, texa, region);

    // The raster lacks a texel the hash needs.
    if (!hash) {
        return nullptr;
    }

    const auto bits = texture_bits(tex0, texa);

    const std::uint64_t palette_hash =
        palette.empty() ? 0 : XXH3_64bits(palette.data(), palette.size_bytes());
    // A region's picture is named by the region's size as well.
    const auto found = files.find(
        region ? region_key(*hash, palette_hash, region.size(), bits)
               : key(*hash, palette_hash, bits)
    );

    // A texture the pack has no picture of stays the game's.
    if (found == files.end()) {
        return nullptr;
    }

    return &found->second;
}

// The pack's picture of an indexed texture in `file`, shared with the cache; empty when its file
// is unreadable, or (with `pending`) it is still being read.
Picture find(const fs::path& file, AlphaScale alpha, bool* pending, Hold hold = Hold::No) {
    // Get the replacement picture from the cache or load it from disk and cache it.
    auto replacement = picture_for(file, alpha, pending, hold);

    // Missing or invalid files leave the original texture intact.
    if (replacement) {
        note_use();
    }

    return replacement;
}

}  // namespace

std::optional<gs::Tex0> indexed8_tex0(int width, int height, bool high) {
    const auto across = static_cast<unsigned>(width);
    const auto down = static_cast<unsigned>(height);

    // PCSX2 names textures only up to the largest side and in powers of two.
    if (!enabled() || across > kMaxTextureSide || down > kMaxTextureSide
        || !std::has_single_bit(across) || !std::has_single_bit(down)) {
        return std::nullopt;
    }

    gs::Tex0 tex0{};

    tex0.psm = high ? gs::kPsmt8h : gs::kPsmt8;
    tex0.tw = static_cast<std::uint32_t>(std::countr_zero(across));
    tex0.th = static_cast<std::uint32_t>(std::countr_zero(down));

    return tex0;
}

Picture find_drawn(
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool* pending,
    const gs::Texa& texa
) {
    const fs::path* file = file_for(tex0, texa, raster, palette);

    return file != nullptr ? find(*file, alpha, pending) : Picture{};
}

bool take(
    Rgba8Image& image, const Picture& picture, std::shared_ptr<const CompressedImage>& drawn
) {
    // Blocks are drawn as they are; the image keeps the game's texels.
    if (picture.blocks != nullptr) {
        drawn = picture.blocks;
        return true;
    }

    // Texels are copied into the image.
    if (picture.image != nullptr) {
        image = *picture.image;
        return true;
    }

    return false;
}

bool replace(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool* pending
) {
    // Only indexed textures come here (crops and level images), whose names take no TEXA.
    const fs::path* file = file_for(tex0, {}, raster, palette);

    const auto replacement =
        file != nullptr ? texels(*file, alpha, find(*file, alpha, pending)) : nullptr;

    // Without a picture the image stays as it is.
    if (!replacement) {
        return false;
    }

    image = *replacement;

    return true;
}

bool may_have_crops(const gs::Tex0& tex0) {
    return crop_formats.contains(texture_bits(tex0));
}

std::array<int, 2> crop_extent(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    const auto* entries = crops_for(tex0, palette);

    // No crops for this texture leaves its extent as it is.
    if (!entries) {
        return {};
    }

    std::array extent{tex0.width(), tex0.height()};

    // The extent grows to hold every crop.
    for (const auto& crop : *entries) {
        extent[0] = std::max(extent[0], crop.right);
        extent[1] = std::max(extent[1], crop.bottom);
    }

    return extent;
}

bool replace_crops(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    std::array<int, 2> extent,
    bool* pending
) {
    const auto* entries = crops_for(tex0, palette);

    const auto [width, height] = extent;

    // No crops, an extent smaller than the texture, a raster of the wrong size or no picture:
    // nothing is replaced.
    if (!entries || width < tex0.width() || height < tex0.height()
        || raster.size() != static_cast<std::size_t>(width) * height || image.pixels.empty()) {
        return false;
    }

    // What the atlas is made of: the texels it covers, their colours and the picture under the
    // crops (the original or a whole-texture replacement).
    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    const std::array<std::int32_t, 6> sizes{
        width, height, tex0.width(), tex0.height(), image.width, image.height
    };
    XXH3_64bits_update(&state, sizes.data(), sizeof(sizes));
    XXH3_64bits_update(&state, raster.data(), raster.size());
    XXH3_64bits_update(&state, palette.data(), palette.size_bytes());
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());
    const std::uint64_t atlas_key = XXH3_64bits_digest(&state);

    // An atlas composed earlier from the same inputs is used as it is.
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        note_use();
        return true;
    }

    std::uint64_t generation = 0;

    {
        const std::lock_guard guard(atlas_lock);
        generation = atlas_generation;
    }

    // The crops whose texels match, with their pictures. While any of them is still being read in
    // the background the original is drawn: the atlas is composed once, when all are ready, not
    // again for each picture as it arrives.
    struct Match {
        const Crop* crop;
        std::shared_ptr<const Rgba8Image> picture;
    };

    std::vector<Match> matches;
    bool waiting = false;

    // Match each crop against the texture's indices.
    for (const auto& crop : *entries) {
        // A crop past the texture's extent cannot match.
        if (crop.right > width || crop.bottom > height) {
            continue;
        }

        const int w = crop.right - crop.left;
        // PCSX2 hashes a region's expanded indices row by row, even for swizzled textures.
        XXH3_state_t hash;

        XXH3_64bits_reset(&hash);

        // Hash the crop's rows of indices.
        for (int y = crop.top; y < crop.bottom; ++y) {
            XXH3_64bits_update(&hash, raster.data() + y * width + crop.left, w);
        }

        // Indices that differ from the crop's hash are another texture's.
        if (XXH3_64bits_digest(&hash) != crop.hash) {
            continue;
        }

        bool later = false;

        auto picture = texels(
            crop.file,
            AlphaScale::Gs,
            picture_for(crop.file, AlphaScale::Gs, pending != nullptr ? &later : nullptr)
        );
        waiting = waiting || later;

        // Only a picture that was read is used.
        if (picture) {
            matches.push_back({&crop, std::move(picture)});
        }
    }

    // Some picture is still being read: the original is drawn and the caller asks again.
    if (waiting) {
        *pending = true;
        return false;
    }

    Rgba8Image atlas;
    int scale_x = 0, scale_y = 0;

    // Draw each matched picture into the atlas over its crop.
    for (const auto& [crop, picture] : matches) {
        const int w = crop->right - crop->left;
        const int h = crop->bottom - crop->top;

        // The first match sets the atlas's scale, large enough for its picture and the image.
        if (atlas.pixels.empty()) {
            scale_x = std::max({1, (picture->width + w - 1) / w, image.width / tex0.width()});
            scale_y = std::max({1, (picture->height + h - 1) / h, image.height / tex0.height()});

            // A scale that would make the atlas too large skips this match; the next may set a
            // smaller one.
            if (scale_x > kMaxAtlasSide / width || scale_y > kMaxAtlasSide / height
                || kMaxAtlasTexels < static_cast<std::size_t>(width * scale_x) * height * scale_y) {
                continue;
            }

            atlas = Rgba8Image(width * scale_x, height * scale_y);
            // Under the crops: the texture's own picture over its extent, the palette's colours
            // past it.
            blit_scaled(atlas, 0, 0, tex0.width() * scale_x, tex0.height() * scale_y, image);

            // Past the texture's own picture, fill each texel from the palette and the indices.
            for (int y = 0; y < atlas.height; ++y) {
                const int sy = y / scale_y;
                const int from = sy < tex0.height() ? tex0.width() * scale_x : 0;

                // Inside the texture's rows only the part right of its picture is filled; below it,
                // the whole row.
                for (int x = from; x < atlas.width; ++x) {
                    atlas.set_texel(x, y, palette[raster[sy * width + x / scale_x]]);
                }
            }
        }

        blit_scaled(
            atlas, crop->left * scale_x, crop->top * scale_y, w * scale_x, h * scale_y, *picture
        );
        log::verbose("PCSX2 cropped texture: {}", path_text(crop->file.filename()));
    }

    // No crop could be drawn, so nothing is replaced.
    if (atlas.pixels.empty()) {
        return false;
    }

    auto shared = std::make_shared<const Rgba8Image>(std::move(atlas));

    image = *shared;
    keep_atlas(atlas_key, generation, std::move(shared));
    note_use();

    return true;
}

Region source_region(const gs::Tex0& tex0, const gs::Clamp& clamp) {
    Region region;
    const auto columns = static_cast<std::uint32_t>(tex0.width());
    const auto rows = static_cast<std::uint32_t>(tex0.height());

    // REGION_CLAMP samples MINU to MAXU, a part when it is narrower than the texture or lies past
    // it. REGION_REPEAT keeps the bits of MAXU under the mask MINU. (documented: PCSX2's
    // SourceRegion::Create.)
    if (clamp.wms == gs::Wrap::RegionClamp && clamp.maxu >= clamp.minu) {
        const std::uint32_t width = clamp.maxu - clamp.minu + 1;

        // Only a part: narrower than the texture, or past its edge.
        if (width < columns || clamp.maxu >= columns) {
            region.has_x = true;
            region.left = static_cast<int>(clamp.minu);
            region.right = static_cast<int>(clamp.maxu + 1);
        }
    } else if (clamp.wms == gs::Wrap::RegionRepeat && clamp.minu != 0) {
        const std::uint32_t width = ((clamp.minu | clamp.maxu) - clamp.maxu) + 1;

        // Only a part: the masked width is narrower, or the fixed bits move it.
        if (width < columns || (clamp.maxu != 0 && width <= columns)) {
            region.has_x = true;
            region.left = static_cast<int>(clamp.maxu);
            region.right = static_cast<int>((clamp.minu | clamp.maxu) + 1);
        }
    }

    // The rows, as the columns.
    if (clamp.wmt == gs::Wrap::RegionClamp && clamp.maxv >= clamp.minv) {
        const std::uint32_t height = clamp.maxv - clamp.minv + 1;

        // Only a part, as for the columns.
        if (height < rows || clamp.maxv >= rows) {
            region.has_y = true;
            region.top = static_cast<int>(clamp.minv);
            region.bottom = static_cast<int>(clamp.maxv + 1);
        }
    } else if (clamp.wmt == gs::Wrap::RegionRepeat && clamp.minv != 0) {
        const std::uint32_t height = ((clamp.minv | clamp.maxv) - clamp.maxv) + 1;

        // Only a part, as for the columns.
        if (height < rows || (clamp.maxv != 0 && height <= rows)) {
            region.has_y = true;
            region.top = static_cast<int>(clamp.maxv);
            region.bottom = static_cast<int>((clamp.minv | clamp.maxv) + 1);
        }
    }

    return region;
}

bool may_have_region(const gs::Tex0& tex0, const gs::Texa& texa, const Region& region) {
    const auto size = region.size();

    return region && region_sizes.contains({texture_bits(tex0, texa), size[0], size[1]});
}

bool replace_region(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region,
    bool* pending
) {
    const int left = region.has_x ? region.left : 0;
    const int top = region.has_y ? region.top : 0;
    const int right = region.has_x ? region.right : tex0.width();
    const int bottom = region.has_y ? region.bottom : tex0.height();

    // A region past the texture's TW or TH reads other memory: such names are not looked up.
    if (!may_have_region(tex0, texa, region) || image.pixels.empty() || right > tex0.width()
        || bottom > tex0.height()) {
        return false;
    }

    const fs::path* file = file_for(tex0, texa, raster, palette, region);

    const auto picture = file != nullptr
                             ? texels(*file, AlphaScale::Gs, find(*file, AlphaScale::Gs, pending))
                             : nullptr;

    // The pack has no picture of this region, or it is still being read.
    if (!picture) {
        return false;
    }

    // The atlas of the same picture over the same texture is kept: the pool converts a texture
    // again after it goes unused for a while.
    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    const std::string name = path_text(*file);
    const std::array<std::int32_t, 6> place{left, top, right, bottom, image.width, image.height};

    XXH3_64bits_update(&state, name.data(), name.size());
    XXH3_64bits_update(&state, place.data(), sizeof(place));
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());
    const std::uint64_t atlas_key = XXH3_64bits_digest(&state);

    // Composed before from the same picture and texture.
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        return true;
    }

    std::uint64_t generation = 0;

    {
        const std::lock_guard guard(atlas_lock);
        generation = atlas_generation;
    }

    // The atlas is the texture at the picture's scale (or the image's, when it is larger), with
    // the picture over the region. The same limits as a crop atlas.
    const int width = right - left;
    const int height = bottom - top;

    const int scale_x =
        std::max({1, (picture->width + width - 1) / width, image.width / tex0.width()});
    const int scale_y =
        std::max({1, (picture->height + height - 1) / height, image.height / tex0.height()});

    // Too big an atlas: the region keeps the game's texels.
    if (scale_x > kMaxAtlasSide / tex0.width() || scale_y > kMaxAtlasSide / tex0.height()
        || kMaxAtlasTexels < static_cast<std::size_t>(tex0.width() * scale_x)
                                 * static_cast<std::size_t>(tex0.height() * scale_y)) {
        return false;
    }

    Rgba8Image atlas(tex0.width() * scale_x, tex0.height() * scale_y);

    blit_scaled(atlas, 0, 0, atlas.width, atlas.height, image);
    blit_scaled(atlas, left * scale_x, top * scale_y, width * scale_x, height * scale_y, *picture);
    auto shared = std::make_shared<const Rgba8Image>(std::move(atlas));

    image = *shared;
    keep_atlas(atlas_key, generation, std::move(shared));
    log::verbose("PCSX2 region texture: {}", path_text(file->filename()));

    return true;
}

bool replace_indexed8(
    Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool high,
    bool* pending
) {
    const auto tex0 = indexed8_tex0(image.width, image.height, high);

    return tex0 && replace(image, *tex0, indices, palette, alpha, pending);
}

Picture find_indexed8(
    int width,
    int height,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    Hold hold
) {
    const auto tex0 = indexed8_tex0(width, height, false);
    const fs::path* file = tex0 ? file_for(*tex0, {}, indices, palette) : nullptr;

    // No file in the pack names this texture.
    if (file == nullptr) {
        return {};
    }

    auto picture = find(*file, alpha, nullptr, hold);

    // A level texture has a mip chain, which the GPU cannot make from blocks: one level alone is
    // decoded here, on the load's reading threads, not on the render thread.
    if (picture.blocks != nullptr && picture.blocks->levels.size() == 1
        && (picture.blocks->width > 1 || picture.blocks->height > 1)) {
        return {texels(*file, alpha, picture), nullptr};
    }

    return picture;
}

void release_held() {
    const std::lock_guard guard(cache_lock);

    // Release every picture the loading level held.
    for (auto& [key, cached] : cached_pictures) {
        cached.held = false;
    }

    make_room(0);
}

}  // namespace openrac::renderer::pcsx2_pack
