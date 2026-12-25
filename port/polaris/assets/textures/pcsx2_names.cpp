// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The names of a PCSX2 pack's pictures: read from the files, and made from the game's texture memory
// the way PCSX2 hashes it.

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>

#include "common/log.h"
#include "common/system_info.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/pcsx2_pack_internal.h"

#define XXH_INLINE_ALL  // NOLINT(readability-identifier-naming): xxHash's own switch
#include <xxhash.h>

namespace openrac::renderer::pcsx2_pack {

namespace {

namespace fs = std::filesystem;

}  // namespace

State& state() {
    static State s;

    return s;
}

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

std::string region_key(
    std::uint64_t texture, std::uint64_t palette, std::array<int, 2> size, std::uint32_t bits
) {
    return std::format("{:x}-{:x}-r{}x{}-{:08x}", texture, palette, size[0], size[1], bits);
}

namespace {

template <class Integer>
bool hex(std::string_view part, Integer& value) {
    const auto end = part.data() + part.size();
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): from_chars is given the end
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

}  // namespace

std::uint32_t texture_bits(const gs::Tex0& tex0, const gs::Texa& texa) {
    std::uint32_t bits = tex0.psm | (tex0.tw << 6) | (tex0.th << 10);

    // TEXA changes the colours of these formats, so the same texels make another picture.
    if (takes_texa(tex0.psm)) {
        bits |= (std::uint32_t{texa.ta0} << kTa0Shift) | (std::uint32_t{texa.aem} << kAemShift)
                | (std::uint32_t{texa.ta1} << kTa1Shift);
    }

    return bits;
}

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

namespace {

// Old names carry the region's corners: X's min and max (exclusive) in the low word, Y's in the
// high word, 16 bits each (documented: PCSX2's SourceRegion).
constexpr int kMinXShift = 0;
constexpr int kMaxXShift = 16;
constexpr int kMinYShift = 32;
constexpr int kMaxYShift = 48;

// One side of an old name's corners.
int corner(std::uint64_t area, int shift) {
    return static_cast<int>((area >> shift) & 0xFFFF);
}

// Adds an old region name of an 8-bit texture as a crop, which the pool composes into an atlas
// even past TW and TH (replace_crops).
void add_crop(
    std::uint64_t area,
    std::uint64_t texture,
    std::uint64_t palette,
    std::uint32_t bits,
    const fs::path& path
) {
    State& s = state();

    Crop crop{
        corner(area, kMinXShift),
        corner(area, kMinYShift),
        corner(area, kMaxXShift),
        corner(area, kMaxYShift),
        texture,
        path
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
        s.crops[key(0, palette, bits)].push_back(std::move(crop));
        s.crop_formats.insert(bits);
    }
}

// A `64x32` region part: its width and height.
std::optional<std::array<int, 2>> region_size(std::string_view part) {
    const auto x = part.find('x');
    std::array<int, 2> size{};

    // Both sides are whole decimal numbers, as PCSX2 writes them.
    if (x == std::string_view::npos
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): from_chars is given the end
        || std::from_chars(part.data(), part.data() + x, size[0]).ptr != part.data() + x
        || std::from_chars(part.data() + x + 1, part.data() + part.size(), size[1]).ptr
               != part.data() + part.size()) {
        return std::nullopt;
    }

    return size;
}

// A name's dash-separated parts: two to four of them.
struct NameParts {
    std::array<std::string_view, 4> parts{};
    std::size_t count = 0;
};

// The parts of a name split on its dashes; nothing when it has more than four (a `-mip1` level,
// say, is another kind of file).
std::optional<NameParts> split_name(std::string_view name) {
    NameParts split;

    // Each pass takes the text up to the next dash, or to the end of the name.
    for (std::size_t from = 0; from <= name.size();) {
        const auto dash = std::min(name.find('-', from), name.size());

        // A fifth part makes another kind of file (a `-mip1` level, say).
        if (split.count == split.parts.size()) {
            return std::nullopt;
        }

        split.parts[split.count++] = name.substr(from, dash - from);
        from = dash + 1;
    }

    return split;
}

// The key of a name with region part `region` (after its `r`): by the region's size, which PCSX2
// writes now, or by the corners of older versions. An old 8-bit name is a crop (kept in `crops`),
// and gives no key; nor does a region part that is neither.
std::optional<std::string> region_name_key(
    std::string_view region,
    std::uint64_t texture,
    std::uint64_t palette,
    std::uint32_t bits,
    const fs::path& path
) {
    std::array<int, 2> size{};
    std::uint64_t area = 0;

    // Size names are what PCSX2 writes now; corner names come from older versions.
    if (const auto found = region_size(region)) {
        size = *found;
    } else if (hex(region, area) && area != 0) {
        // An old 8-bit name is a crop, which the pool composes past TW and TH too.
        if ((bits & 63u) == gs::kPsmt8) {
            add_crop(area, texture, palette, bits, path);
            return std::nullopt;
        }

        // PCSX2 reads any other old name by its region's size alone, so this does too.
        size =
            {corner(area, kMaxXShift) - corner(area, kMinXShift),
             corner(area, kMaxYShift) - corner(area, kMinYShift)};
    } else {
        return std::nullopt;
    }

    state().region_sizes.emplace(bits, size[0], size[1]);

    return region_key(texture, palette, size, bits);
}

}  // namespace

std::optional<std::string> parse_key(std::string_view name, const fs::path& path) {
    const auto split = split_name(name);

    // More parts than a texture's name has.
    if (!split) {
        return std::nullopt;
    }

    const auto& [parts, count] = *split;
    std::uint64_t texture = 0;
    std::uint64_t palette = 0;
    std::uint32_t bits = 0;
    const std::string_view last = parts[count - 1];

    // The last part is the format bits, eight hex digits; the first is the texture's hash.
    if (count < 2 || last.size() != 8 || !hex(last, bits) || !hex(parts[0], texture)) {
        return std::nullopt;
    }

    // Older packs recorded TCC in bit 14. Modern PCSX2 ignores it.
    bits &= ~0x4000u;

    // The region is the part before the bits that starts with `r`; a palette hash never does.
    const bool has_region = count >= 3 && parts[count - 2].starts_with('r');
    const std::size_t palette_parts = count - 2 - (has_region ? 1 : 0);

    // At most one palette hash, between the texture's hash and the region.
    if (palette_parts > 1 || (palette_parts == 1 && !hex(parts[1], palette))) {
        return std::nullopt;
    }

    // A whole texture's name.
    if (!has_region) {
        return key(texture, palette, bits);
    }

    return region_name_key(parts[count - 2].substr(1), texture, palette, bits, path);
}

namespace {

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

// How a format's texels lie in a GS block as PCSX2 hashes it.
struct BlockLayout {
    std::array<int, 2> block;                 // the block's size in texels
    const std::vector<std::uint16_t>* order;  // block_order() of the format
    std::size_t bytes_per_unit;               // a texel's bytes, a whole one at least
    int bits;                                 // a texel's bits
};

// The block layout of 32-bit colour, 8 or 4-bit indices (`psm`); any other format is 32-bit's.
BlockLayout block_layout(std::uint8_t psm) {
    static const auto order32 = block_order(gs::kPsmct32, kBlock32, 32, 1);
    static const auto order8 = block_order(gs::kPsmt8, kBlock8, 8, 2);
    static const auto order4 = block_order(gs::kPsmt4, kBlock4, 4, 2);

    // 4-bit indices pack two texels a byte.
    if (psm == gs::kPsmt4) {
        return {kBlock4, &order4, 1, 4};
    }

    // 8-bit indices, a byte a texel.
    if (psm == gs::kPsmt8) {
        return {kBlock8, &order8, 1, 8};
    }

    return {kBlock32, &order32, 4, 32};
}

// The memory of the block at `at` (its first texel) of `raster`, `width` texels wide, in `bytes`.
void fill_block(
    std::span<std::uint8_t> bytes,
    std::span<const std::uint8_t> raster,
    const BlockLayout& layout,
    int width,
    std::array<int, 2> at
) {
    const std::vector<std::uint16_t>& order = *layout.order;

    std::fill(bytes.begin(), bytes.end(), std::uint8_t{0});

    // Each unit of the block's memory takes its texel's bits.
    for (std::size_t unit = 0; unit < order.size(); ++unit) {
        const int x = at[0] + order[unit] % layout.block[0];
        const int y = at[1] + order[unit] / layout.block[0];

        const auto n = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                       + static_cast<std::size_t>(x);

        // 4-bit units fill a byte two at a time, the even one in the low nibble.
        if (layout.bits == 4) {
            bytes[unit / 2] |= static_cast<std::uint8_t>(nibble(raster, n) << ((unit & 1) * 4));
        } else {
            std::memcpy(
                bytes.data() + unit * layout.bytes_per_unit,
                raster.data() + n * layout.bytes_per_unit,
                layout.bytes_per_unit
            );
        }
    }
}

// PCSX2's hash of the texels a whole-block texture covers: its GS blocks in raster block order,
// each 256 bytes as memory holds them (GSTextureCache.cpp, HashTextureLevel). `rows` may pass
// the region's bottom to the next whole block, as PCSX2 reads it.
std::optional<std::uint64_t> block_hash(
    std::span<const std::uint8_t> raster, std::uint8_t psm, int width, int columns, int rows
) {
    const BlockLayout layout = block_layout(psm);

    const std::size_t height =
        raster.size() * 8 / static_cast<std::size_t>(layout.bits) / static_cast<std::size_t>(width);

    // The region's last block row may pass the texels read: then nothing hashes as PCSX2's.
    if (static_cast<std::size_t>(rows) > height) {
        return std::nullopt;
    }

    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    std::array<std::uint8_t, kBlockBytes> bytes{};

    // Blocks in raster order, a row of blocks at a time, as PCSX2 walks them.
    for (int by = 0; by < rows; by += layout.block[1]) {
        // Across the row of blocks.
        for (int bx = 0; bx < columns; bx += layout.block[0]) {
            fill_block(bytes, raster, layout, width, {bx, by});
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

}  // namespace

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

namespace {

// Doubles the alpha of `picture`, clamped at 255 (AlphaScale::Full): the pack's pictures keep the
// GS scale, where 0x80 is opaque.
void double_alpha(Rgba8Image& picture) {
    // The alpha byte is the fourth of each texel.
    for (std::size_t a = 3; a < picture.pixels.size(); a += 4) {
        picture.pixels[a] = static_cast<std::uint8_t>(std::min(255, picture.pixels[a] * 2));
    }
}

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
    if (blocks->levels.size() == 1
        && !state().told_one_level.exchange(true, std::memory_order_relaxed)) {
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

}  // namespace

Picture load(const fs::path& path, AlphaScale alpha) {
    State& s = state();

    s.pictures_read.fetch_add(1, std::memory_order_relaxed);
    const bool dds = lowercase(path_text(path.extension())) == ".dds";

    // With blocks wanted, a DDS is kept as its blocks when it can be.
    if (dds && s.blocks_taken.load(std::memory_order_relaxed)) {
        // Blocks that do not fit fall through to the RGBA8 read below.
        if (auto picture = dds_blocks(path, alpha)) {
            return *picture;
        }
    }

    std::optional<Rgba8Image> image;

    // A DDS is read here; a PNG by the caller's loader, when it gave one.
    if (dds) {
        image = load_dds(path);
    } else if (s.read_png != nullptr) {
        image = s.read_png(path);
    }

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

std::size_t picture_bytes(const Picture& picture) {
    return (picture.image != nullptr ? picture.image->pixels.size() : 0)
           + (picture.blocks != nullptr ? picture.blocks->bytes() : 0);
}

std::string cache_key(const fs::path& path, AlphaScale alpha) {
    return path_text(path) + (alpha == AlphaScale::Full ? "\x1f" : "\x1e");
}

namespace {

// The most the cache may hold now: its limit, or less when the system has little memory left, but
// never under the floor. Called with the cache's lock held.
std::size_t limit_now(const Cache& cache) {
    const std::uint64_t available = system_info::available_memory_bytes();

    // A system that does not say leaves the limit as it is.
    if (available == 0) {
        return cache.limit;
    }

    return memory_limit(cache.bytes, cache.limit, available);
}

}  // namespace

void make_room(Cache& cache, std::size_t bytes) {
    const std::size_t limit = limit_now(cache);

    // Drop one picture per pass until the new one fits.
    while (cache.bytes + bytes > limit) {
        auto oldest = cache.pictures.end();

        // Find the least recently used picture that no loading level holds.
        for (auto it = cache.pictures.begin(); it != cache.pictures.end(); ++it) {
            // A held picture is skipped; of the rest, the one used longest ago wins.
            if (!it->second.held
                && (oldest == cache.pictures.end() || it->second.used < oldest->second.used)) {
                oldest = it;
            }
        }

        // Every picture left is held by a level that is loading: the cache goes past its limit
        // until release_held(), as the level keeps them all anyway.
        if (oldest == cache.pictures.end()) {
            return;
        }

        // The warning is logged once per pack.
        if (!cache.told_full) {
            cache.told_full = true;
            log::warn(
                "PCSX2 texture pack: the cache is full at {} MB and reads pictures again; a DDS "
                "(BC) pack takes 4 to 8 times less memory",
                limit >> 20
            );
        }

        cache.bytes -= oldest->second.bytes;
        cache.pictures.erase(oldest);
    }
}

Picture read_cached(const fs::path& path, AlphaScale alpha, Hold hold) {
    Cache& cache = state().cache;
    const std::string key = cache_key(path, alpha);
    const bool held = hold == Hold::UntilReleased;
    std::uint64_t generation = 0;

    {
        const std::lock_guard guard(cache.lock);

        // A cached picture is marked used now, and held when this caller holds it.
        if (const auto found = cache.pictures.find(key); found != cache.pictures.end()) {
            found->second.used = ++cache.uses;
            found->second.held = found->second.held || held;
            return found->second.picture;
        }

        generation = cache.pack_generation;
    }
    auto picture = load(path, alpha);

    // A file that cannot be read is not cached.
    if (!picture) {
        return {};
    }

    const std::size_t bytes = picture_bytes(picture);
    const std::lock_guard guard(cache.lock);

    // Too big for the cache, or read for a pack (or block support) that has changed since.
    if ((bytes > cache.limit && !held) || generation != cache.pack_generation) {
        return picture;
    }

    make_room(cache, bytes);
    const auto [found, added] =
        cache.pictures.try_emplace(key, CachedPicture{picture, bytes, ++cache.uses, held});

    // Only a new entry adds to the total; another reader may have cached the same picture first.
    if (added) {
        cache.bytes += bytes;
    }

    return found->second.picture;
}

Picture cached_only(const std::string& key) {
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);

    // A cached picture is marked used now.
    if (const auto found = cache.pictures.find(key); found != cache.pictures.end()) {
        found->second.used = ++cache.uses;
        return found->second.picture;
    }

    return {};
}

bool room_left() {
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);

    return cache.bytes + (std::size_t{16} << 20) <= limit_now(cache);
}

std::shared_ptr<const Rgba8Image> texels(
    const fs::path& path, AlphaScale alpha, const Picture& picture
) {
    // Texels the picture already has, or no blocks to decode, are given back as they are.
    if (picture.image != nullptr || picture.blocks == nullptr) {
        return picture.image;
    }

    auto image = std::make_shared<const Rgba8Image>(decode_blocks(*picture.blocks));
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);
    const auto found = cache.pictures.find(cache_key(path, alpha));

    // Kept only in place of the same blocks: the cache may have dropped or replaced them meanwhile.
    if (found == cache.pictures.end() || found->second.picture.blocks != picture.blocks) {
        return image;
    }

    cache.bytes -= found->second.bytes;
    found->second.picture = {image, nullptr};
    found->second.bytes = image->pixels.size();
    cache.bytes += found->second.bytes;

    return image;
}

Picture picture_for(const fs::path& path, AlphaScale alpha, bool* pending, Hold hold) {
    State& s = state();

    // A caller that can wait gets the picture from the background readers when they are on.
    if (pending != nullptr && s.async_loading) {
        return s.loader.get(path, alpha, *pending);
    }

    return read_cached(path, alpha, hold);
}

void note_use() {
    // Log the first replacement once per pack.
    if (!state().told_first_use.exchange(true, std::memory_order_relaxed)) {
        log::info("PCSX2 texture pack: first texture replaced");
    }
}

Picture find(const fs::path& file, AlphaScale alpha, bool* pending, Hold hold) {
    // Get the replacement picture from the cache or load it from disk and cache it.
    auto replacement = picture_for(file, alpha, pending, hold);

    // Missing or invalid files leave the original texture intact.
    if (replacement) {
        note_use();
    }

    return replacement;
}

}  // namespace openrac::renderer::pcsx2_pack
