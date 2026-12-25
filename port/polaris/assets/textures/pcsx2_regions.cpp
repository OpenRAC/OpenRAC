// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Parts of a PCSX2 pack's pictures: a drawn region put together from the pictures it covers.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <memory>
#include <mutex>

#include "common/log.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/pcsx2_pack_internal.h"

#define XXH_INLINE_ALL  // NOLINT(readability-identifier-naming): xxHash's own switch
#include <xxhash.h>

namespace openrac::renderer::pcsx2_pack {

namespace {

namespace fs = std::filesystem;

const std::vector<Crop>* crops_for(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    // Cropped replacements exist only for 8-bit indexed textures with a full 256-colour palette.
    if (tex0.psm != gs::kPsmt8 || palette.size() != 256) {
        return nullptr;
    }

    const auto& crops = state().crops;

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

std::shared_ptr<const Rgba8Image> composed_atlas(std::uint64_t key) {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    // Look for an atlas composed earlier from the same inputs.
    for (auto& atlas : atlases.composed) {
        // A match is marked used now, so the oldest atlas is the one dropped.
        if (atlas.key == key) {
            atlas.used = ++atlases.uses;
            return atlas.image;
        }
    }

    return nullptr;
}

// The atlases' generation now: an atlas composed for it is kept only while the pack stays.
std::uint64_t atlas_generation() {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    return atlases.generation;
}

void keep_atlas(
    std::uint64_t key, std::uint64_t generation, std::shared_ptr<const Rgba8Image> image
) {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    // An atlas composed for a pack that has changed since is not kept.
    if (generation != atlases.generation) {
        return;
    }

    // Make room by dropping the least recently used atlas.
    if (atlases.composed.size() >= kAtlasesKept) {
        atlases.composed.erase(
            std::ranges::min_element(atlases.composed, {}, &ComposedAtlas::used)
        );
    }

    atlases.composed.push_back({key, std::move(image), ++atlases.uses});
}

}  // namespace

void forget_atlases() {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    atlases.composed.clear();
    ++atlases.generation;
}

namespace {

// A rectangle of an atlas: its first texel and its size.
struct Place {
    int x;
    int y;
    int width;
    int height;
};

// Copies `picture` scaled (nearest) into `place` of `atlas`. The source column of each texel is
// worked out once for the whole rectangle.
void blit_scaled(Rgba8Image& atlas, Place place, const Rgba8Image& picture) {
    std::vector<int> columns(static_cast<std::size_t>(place.width));

    // Work out the source column of each destination column once.
    for (int i = 0; i < place.width; ++i) {
        columns[static_cast<std::size_t>(i)] =
            static_cast<int>(std::int64_t{i} * picture.width / place.width);
    }

    // Copy each destination row from its nearest source row.
    for (int row = 0; row < place.height; ++row) {
        const int from = static_cast<int>(std::int64_t{row} * picture.height / place.height);

        const std::uint8_t* in =
            picture.pixels.data()
            + static_cast<std::size_t>(from) * static_cast<std::size_t>(picture.width) * 4;
        std::uint8_t* out =
            atlas.pixels.data()
            + (static_cast<std::size_t>(place.y + row) * static_cast<std::size_t>(atlas.width)
               + static_cast<std::size_t>(place.x))
                  * 4;

        // Copy each texel from its source column.
        for (int i = 0; i < place.width; ++i) {
            std::memcpy(
                out + static_cast<std::size_t>(i) * 4,
                in + static_cast<std::size_t>(columns[static_cast<std::size_t>(i)]) * 4,
                4
            );
        }
    }
}

}  // namespace

bool may_have_crops(const gs::Tex0& tex0) {
    return state().crop_formats.contains(texture_bits(tex0));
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

namespace {

// What a crop atlas is made of: the texture, its indices over the crops' extent and its colours.
struct CropSource {
    const gs::Tex0& tex0;
    std::span<const std::uint8_t> raster;  // extent[0] x extent[1] indices
    std::span<const std::uint32_t> palette;
    std::array<int, 2> extent;
};

// A crop whose indices match, with its picture.
struct CropMatch {
    const Crop* crop;
    std::shared_ptr<const Rgba8Image> picture;
};

// The key of the atlas of `source`'s crops over `image`: the texels it covers, their colours and
// the picture under the crops (the original or a whole-texture replacement).
std::uint64_t crop_atlas_key(const CropSource& source, const Rgba8Image& image) {
    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    const std::array<std::int32_t, 6> sizes{
        source.extent[0],
        source.extent[1],
        source.tex0.width(),
        source.tex0.height(),
        image.width,
        image.height
    };
    XXH3_64bits_update(&state, sizes.data(), sizeof(sizes));
    XXH3_64bits_update(&state, source.raster.data(), source.raster.size());
    XXH3_64bits_update(&state, source.palette.data(), source.palette.size_bytes());
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());

    return XXH3_64bits_digest(&state);
}

// Whether the indices under `crop` (of a raster `width` wide) are the crop's. PCSX2 hashes a
// region's expanded indices row by row, even for swizzled textures.
bool crop_matches(const Crop& crop, std::span<const std::uint8_t> raster, int width) {
    XXH3_state_t hash;

    XXH3_64bits_reset(&hash);

    // Hash the crop's rows of indices.
    for (int y = crop.top; y < crop.bottom; ++y) {
        XXH3_64bits_update(
            &hash,
            raster.data() + static_cast<std::ptrdiff_t>(y) * width + crop.left,
            static_cast<std::size_t>(crop.right - crop.left)
        );
    }

    return XXH3_64bits_digest(&hash) == crop.hash;
}

// The crops of `entries` whose texels match, with their pictures, into `matches`. True while any
// of them is still being read in the background (only with `pending`).
bool match_crops(
    const std::vector<Crop>& entries,
    const CropSource& source,
    bool* pending,
    std::vector<CropMatch>& matches
) {
    bool waiting = false;

    // Match each crop against the texture's indices.
    for (const auto& crop : entries) {
        // A crop past the texture's extent, or whose indices differ (another texture's), cannot
        // match.
        if (crop.right > source.extent[0] || crop.bottom > source.extent[1]
            || !crop_matches(crop, source.raster, source.extent[0])) {
            continue;
        }

        bool later = false;

        learn_play_picture(crop.file, AlphaScale::Gs);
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

    return waiting;
}

// Fills the atlas past the texture's own picture (`scale` atlas texels a texel) from the palette
// and the indices.
void fill_past_picture(Rgba8Image& atlas, const CropSource& source, std::array<int, 2> scale) {
    const auto [scale_x, scale_y] = scale;

    // Each row of the atlas.
    for (int y = 0; y < atlas.height; ++y) {
        const int sy = y / scale_y;
        const int from = sy < source.tex0.height() ? source.tex0.width() * scale_x : 0;

        // Inside the texture's rows only the part right of its picture is filled; below it,
        // the whole row.
        for (int x = from; x < atlas.width; ++x) {
            atlas.set_texel(
                x,
                y,
                source.palette
                    [source.raster[static_cast<std::size_t>(sy) * source.extent[0] + x / scale_x]]
            );
        }
    }
}

// The atlas of the matched crops' pictures over `image` and the palette's colours past it, at the
// scale the first match that fits sets; empty when none fits.
Rgba8Image compose_crops(
    const std::vector<CropMatch>& matches, const Rgba8Image& image, const CropSource& source
) {
    const auto [width, height] = source.extent;
    Rgba8Image atlas;
    int scale_x = 0;
    int scale_y = 0;

    // Draw each matched picture into the atlas over its crop.
    for (const auto& [crop, picture] : matches) {
        const int w = crop->right - crop->left;
        const int h = crop->bottom - crop->top;

        // The first match sets the atlas's scale, large enough for its picture and the image.
        if (atlas.pixels.empty()) {
            scale_x =
                std::max({1, (picture->width + w - 1) / w, image.width / source.tex0.width()});
            scale_y =
                std::max({1, (picture->height + h - 1) / h, image.height / source.tex0.height()});

            // A scale that would make the atlas too large skips this match; the next may set a
            // smaller one.
            if (scale_x > kMaxAtlasSide / width || scale_y > kMaxAtlasSide / height
                || kMaxAtlasTexels < static_cast<std::size_t>(width * scale_x) * height * scale_y) {
                continue;
            }

            atlas = Rgba8Image(width * scale_x, height * scale_y);
            // Under the crops: the texture's own picture over its extent, the palette's colours
            // past it.
            blit_scaled(
                atlas, {0, 0, source.tex0.width() * scale_x, source.tex0.height() * scale_y}, image
            );
            fill_past_picture(atlas, source, {scale_x, scale_y});
        }

        blit_scaled(
            atlas, {crop->left * scale_x, crop->top * scale_y, w * scale_x, h * scale_y}, *picture
        );
        log::verbose("PCSX2 cropped texture: {}", path_text(crop->file.filename()));
    }

    return atlas;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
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

    const CropSource source{tex0, raster, palette, extent};
    const std::uint64_t atlas_key = crop_atlas_key(source, image);

    // An atlas composed earlier from the same inputs is used as it is.
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        note_use();
        return true;
    }

    const std::uint64_t generation = atlas_generation();
    // The crops whose texels match, with their pictures. While any of them is still being read in
    // the background the original is drawn: the atlas is composed once, when all are ready, not
    // again for each picture as it arrives.
    std::vector<CropMatch> matches;

    // Some picture is still being read: the original is drawn and the caller asks again.
    if (match_crops(*entries, source, pending, matches)) {
        *pending = true;
        return false;
    }

    Rgba8Image atlas = compose_crops(matches, image, source);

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

    return region && state().region_sizes.contains({texture_bits(tex0, texa), size[0], size[1]});
}

namespace {

// The key of the atlas of the picture in `file` over `image` at `region`'s place.
std::uint64_t region_atlas_key(
    const fs::path& file, const std::array<std::int32_t, 4>& corners, const Rgba8Image& image
) {
    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    const std::string name = path_text(file);

    const std::array<std::int32_t, 6> place{
        corners[0], corners[1], corners[2], corners[3], image.width, image.height
    };

    XXH3_64bits_update(&state, name.data(), name.size());
    XXH3_64bits_update(&state, place.data(), sizeof(place));
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());

    return XXH3_64bits_digest(&state);
}

// The texture `tex0` as `image` shows it, at the picture's scale (or the image's, when it is
// larger), with `picture` over the corners (left, top, right, bottom); empty when the atlas would
// be too big. The same limits as a crop atlas.
Rgba8Image region_atlas(
    const gs::Tex0& tex0,
    const Rgba8Image& image,
    const Rgba8Image& picture,
    const std::array<std::int32_t, 4>& corners
) {
    const auto [left, top, right, bottom] = corners;
    const int width = right - left;
    const int height = bottom - top;

    const int scale_x =
        std::max({1, (picture.width + width - 1) / width, image.width / tex0.width()});
    const int scale_y =
        std::max({1, (picture.height + height - 1) / height, image.height / tex0.height()});

    // Too big an atlas: the region keeps the game's texels.
    if (scale_x > kMaxAtlasSide / tex0.width() || scale_y > kMaxAtlasSide / tex0.height()
        || kMaxAtlasTexels < static_cast<std::size_t>(tex0.width() * scale_x)
                                 * static_cast<std::size_t>(tex0.height() * scale_y)) {
        return {};
    }

    Rgba8Image atlas(tex0.width() * scale_x, tex0.height() * scale_y);

    blit_scaled(atlas, {0, 0, atlas.width, atlas.height}, image);
    blit_scaled(atlas, {left * scale_x, top * scale_y, width * scale_x, height * scale_y}, picture);

    return atlas;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
bool replace_region(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region,
    bool* pending
) {
    const std::array<std::int32_t, 4> corners{
        region.has_x ? region.left : 0,
        region.has_y ? region.top : 0,
        region.has_x ? region.right : tex0.width(),
        region.has_y ? region.bottom : tex0.height()
    };

    // A region past the texture's TW or TH reads other memory: such names are not looked up.
    if (!may_have_region(tex0, texa, region) || image.pixels.empty() || corners[2] > tex0.width()
        || corners[3] > tex0.height()) {
        return false;
    }

    const fs::path* file = file_for(tex0, texa, raster, palette, region);

    const auto picture =
        file != nullptr ? texels(*file, AlphaScale::Gs, find_played(*file, AlphaScale::Gs, pending))
                        : nullptr;

    // The pack has no picture of this region, or it is still being read.
    if (!picture) {
        return false;
    }

    // The atlas of the same picture over the same texture is kept: the pool converts a texture
    // again after it goes unused for a while.
    const std::uint64_t atlas_key = region_atlas_key(*file, corners, image);

    // Composed before from the same picture and texture.
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        return true;
    }

    const std::uint64_t generation = atlas_generation();
    Rgba8Image atlas = region_atlas(tex0, image, *picture, corners);

    // Too big an atlas: the region keeps the game's texels.
    if (atlas.pixels.empty()) {
        return false;
    }

    auto shared = std::make_shared<const Rgba8Image>(std::move(atlas));

    image = *shared;
    keep_atlas(atlas_key, generation, std::move(shared));
    log::verbose("PCSX2 region texture: {}", path_text(file->filename()));

    return true;
}

}  // namespace openrac::renderer::pcsx2_pack
