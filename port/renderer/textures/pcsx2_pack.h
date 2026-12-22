// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// PCSX2 texture packs (docs/port/TEXTURE_PACKS.md, "PCSX2 packs"): a folder of PNG and DDS pictures
// named as PCSX2 names a texture (its hash, its palette's, and TEXA for 16 and 24-bit colour),
// found by working out the same names for the port's textures. Also the names of a region a draw's
// CLAMP limits it to, and old names' crops, put back in the texture as an atlas.
//
// Pictures are read into a cache, in the background when asked. Mip level files, depth formats and
// regions past a texture's edge are not used.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

#include "renderer/textures/texture.h"

namespace openrac::renderer::pcsx2_pack {

// A picture of the pack: a DDS's blocks with the mip levels of its file (one or more) when the GPU
// keeps them (take_blocks), else RGBA8 texels. Both are shared with the pack's cache, not copied.
struct Picture {
    std::shared_ptr<const Rgba8Image> image;        // The texels, or null when blocks are kept.
    std::shared_ptr<const CompressedImage> blocks;  // The DDS's blocks, or null.

    // True when the picture has texels or blocks.
    explicit operator bool() const { return image != nullptr || blocks != nullptr; }
};

// Whether a level's picture is kept in the cache past its limit until release_held().
enum class Hold : std::uint8_t {
    No,
    UntilReleased,
};

// Called at startup before any scene or upload can request a replacement.
using LoadPng = std::optional<Rgba8Image> (*)(const std::filesystem::path&);
// Reads the names of the pack in the folder `replacements`, which `load_png` reads PNGs from; an
// empty path turns the pack off. Called at startup.
void configure(const std::filesystem::path& replacements, LoadPng load_png);
// Returns whether the pack has any replacement.
bool enabled();

// Before configure(). `in_background`: a picture a texture needs and the cache lacks is read on
// another thread (a caller that passes `pending` draws the original until then). `precache`:
// reads the whole pack in the background from the start, smallest files first, until the cache
// (larger then) is full.
void set_loading(bool in_background, bool precache);
// Changes each time a picture a caller waited for (`pending`) is ready.
std::uint64_t ready_version();

// The file that lists the pack's pictures met while playing (the HUD, menus, effects and
// particles, not a level's own textures), learnt as they show, for the next runs. Read here; an
// empty path learns nothing. Call it after configure().
void set_play_list(const std::filesystem::path& file);

// Reads the play list's pictures (with `precache`, the whole pack after them) on the readers'
// threads, smallest files first, while the cache has room, so that they are ready the first time
// they show. Called at the start and when a level has loaded. Any thread.
void preload();

// What the pack's cache holds now, for a performance capture.
struct CacheStats {
    std::size_t bytes = 0;     // pictures' bytes held
    std::size_t limit = 0;     // the most it holds (cache_limit_for)
    std::size_t pictures = 0;  // pictures held
    std::size_t queued = 0;    // pictures waiting to be read for a texture
    std::uint64_t read = 0;    // pictures read from storage since configure()
};

// Returns what the cache holds now.
CacheStats cache_stats();

// Whether the GPU takes BC1 to BC3 blocks (TexturePool::takes_blocks). When it does, a DDS is kept
// as its blocks; else, and for any other file, as RGBA8. A change empties the cache.
void take_blocks(bool s3tc);

// The uncompressed GS raster and the unscaled palette in index order.
// The image is changed only after an exact match is decoded successfully.
// `pending`, when not null, lets the picture load in the background: it is set when the picture
// is not ready, and the caller asks again when ready_version() changes.
bool replace(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha = AlphaScale::Full,
    bool* pending = nullptr
);

// The pack's picture of a texture as replace() finds it, shared with the cache and in blocks when
// it has them: for a caller that only draws it. Empty: the pack has none, or (with `pending`) it
// is still being read.
Picture find_drawn(
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha = AlphaScale::Full,
    bool* pending = nullptr,
    const gs::Texa& texa = {}
);

// The Tex0 PCSX2 names an indexed `width` x `height` texture by, or nothing for a size it never
// names (past the GS's 1024 texels a side, or not a power of two). `high`: sent as the top byte
// of 32-bit words (PSMT8H).
std::optional<gs::Tex0> indexed8_tex0(int width, int height, bool high);

// `high`: the name of the same indices sent as the top byte of 32-bit words (PSMT8H).
bool replace_indexed8(
    Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha = AlphaScale::Full,
    bool high = false,
    bool* pending = nullptr
);

// The pack's picture of an indexed `width` x `height` texture, read now and shared with the
// pack's cache instead of copied: a caller that keeps many big pictures holds each once. Blocks
// of one level are decoded, as a level texture needs a mip chain. Empty: the pack has none. Safe to
// call from several threads at once (a level's load reads ahead so).
Picture find_indexed8(
    int width,
    int height,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha = AlphaScale::Full,
    Hold hold = Hold::No
);

// Lets the cache drop the pictures found with Hold::UntilReleased again when it is full.
void release_held();

// Drops pictures from the cache when the system has little memory left. Any thread.
void trim();

// Logs how much the pack's cache holds and how much memory the system has left; nothing without a
// pack.
void log_memory();

// The most a cache of `held` bytes may hold with `available` bytes of memory left in the system: at
// most `limit`, less when under 2 GB would stay available, but never under the cache's floor.
std::size_t memory_limit(std::size_t held, std::size_t limit, std::uint64_t available);

// Old PCSX2 names carry a rectangle in the source texture. The pool reads any
// extra texels past TEX0's nominal extent before asking for a composed atlas.
bool may_have_crops(const gs::Tex0& tex0);
// Returns the size that holds the texture and every crop named for it; 0 x 0 when it has none.
std::array<int, 2> crop_extent(const gs::Tex0& tex0, std::span<const std::uint32_t> palette);
// Draws the pictures of the crops whose indices match `raster` (`extent` wide) over `image`, as
// one atlas. False when nothing was replaced; `pending` is set when a picture is still being read.
bool replace_crops(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    std::array<int, 2> extent,
    bool* pending = nullptr
);

// The part of a texture a draw's CLAMP limits it to, as PCSX2 works it out: the texels from
// left to right and top to bottom (exclusive) on each side the region sets.
struct Region {
    int left = 0;        // First column.
    int top = 0;         // First row.
    int right = 0;       // Column past the last.
    int bottom = 0;      // Row past the last.
    bool has_x = false;  // REGION_CLAMP or REGION_REPEAT limits the columns.
    bool has_y = false;  // The same for the rows.

    // The size PCSX2 names the part by: 0 for a side left whole.
    [[nodiscard]] std::array<int, 2> size() const {
        return {has_x ? right - left : 0, has_y ? bottom - top : 0};
    }

    // True when either side is limited.
    explicit operator bool() const { return has_x || has_y; }

    bool operator==(const Region&) const = default;
};

// The region a draw of `tex0` with `clamp` samples (PCSX2's SourceRegion::Create).
Region source_region(const gs::Tex0& tex0, const gs::Clamp& clamp);

// Whether the pack names a picture of a region of this size and format: only then is the region
// hashed, and the texture converted once for each region drawn.
bool may_have_region(const gs::Tex0& tex0, const gs::Texa& texa, const Region& region);

// The pack's picture of `region` of the texture, put over its texels: `image` becomes an atlas of
// the whole texture at the picture's scale, so a draw's coordinates stay as they are. Regions
// inside the texture only. Arguments as replace() takes them.
bool replace_region(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region,
    bool* pending = nullptr
);

// A DDS file's picture decoded to RGBA8 (its first level), or nothing when it cannot be read.
std::optional<Rgba8Image> load_dds(const std::filesystem::path& file);

// A DXT1, DXT3 or DXT5 DDS file's blocks, every mip level the file holds whole; nothing for another
// format or a file that cannot be read.
std::optional<CompressedImage> read_dds_blocks(const std::filesystem::path& file);

// The first level of BC1 to BC3 `blocks` as RGBA8 texels.
Rgba8Image decode_blocks(const CompressedImage& blocks);

// Doubles the alpha of BC1 to BC3 `blocks` in place, clamped (AlphaScale::Full). False, with the
// blocks unchanged, when a DXT5 block's alpha cannot be doubled inside the block.
bool double_block_alpha(CompressedImage& blocks);

// Whether a texel of the first level of BC1 to BC3 `blocks` has an alpha below `limit`.
bool has_alpha_below(const CompressedImage& blocks, std::uint8_t limit);

}  // namespace openrac::renderer::pcsx2_pack
