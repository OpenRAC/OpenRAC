// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Texture conversion and the texture pool, on synthetic textures: every
// format to RGBA8, CLUT order, TEXA alpha, the chip's layout for textures
// uploaded in another format, and the pool's identities and cache. No GL.
// The expected texels follow from the GS formats' documented layouts and the conversion's rules,
// worked out by hand; the PCSX2 file names carry hashes computed apart from the code under test.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

// NOLINTNEXTLINE(readability-identifier-naming): xxhash reads this exact macro name.
#define XXH_INLINE_ALL
#include <xxhash.h>

#include "check.h"
#include "game/common/particle_texture_cache.h"
#include "renderer/frame/ui_records.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/sharp_cells.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_pack.h"
#include "renderer/textures/texture_pool.h"

namespace {

using namespace openrac::renderer;

// The TEXA the conversions read: alpha 0x10 for TA0 and 0x70 for TA1, no AEM.
constexpr gs::Texa kTexa{0x10, false, 0x70};

// A solid red BC3 block in a DDS file.
using Dds = std::array<std::uint8_t, 144>;

// The 8-bit texture a PCSX2 pack replaces: 32 x 16 indices, two GS blocks.
using PackIndices = std::array<std::uint8_t, 512>;

// The texture's raw palette.
using PackPalette = std::array<std::uint32_t, 256>;

// Returns a solid red BC3 block as a DDS file.
Dds red_bc3_dds() {
    Dds dds{};

    dds[0] = 'D';
    dds[1] = 'D';
    dds[2] = 'S';
    dds[3] = ' ';
    dds[4] = 124;
    dds[12] = dds[16] = 4;
    dds[76] = 32;
    dds[80] = 4;
    dds[84] = 'D';
    dds[85] = 'X';
    dds[86] = 'T';
    dds[87] = '5';
    dds[128] = 64;
    dds[137] = 0xf8;

    return dds;
}

// Writes `dds` to `file`.
void write_dds(const std::filesystem::path& file, const Dds& dds) {
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(dds.data()), static_cast<std::streamsize>(dds.size()));
}

// Returns an 8-bit pattern that differs in every block.
PackIndices pack_indices() {
    PackIndices indices{};

    // An 8-bit pattern that differs in every block.
    for (std::size_t i = 0; i < indices.size(); ++i) {
        indices[i] = static_cast<std::uint8_t>(i * 13 + (i / 32) * 29);
    }

    return indices;
}

// Returns a palette whose entries differ, so each hashes apart.
PackPalette pack_palette() {
    PackPalette palette{};

    // The palette's entries differ, so each hashes apart.
    for (std::size_t i = 0; i < palette.size(); ++i) {
        palette[i] = 0x80200000 + static_cast<std::uint32_t>(i);
    }

    return palette;
}

// A native 2D image (TexturePool::ui_image) is found by the game's own indices and palette, not
// by where the chip kept it: with them it takes the pack's picture, without them it stays.
void check_ui_image(const PackIndices& indices, const PackPalette& palette) {
    TexturePool images;
    const Rgba8Image decoded(32, 16);
    UiIndexed source;

    source.indices.assign(indices.begin(), indices.end());
    source.palette.assign(palette.begin(), palette.end());
    const TextureHandle plain = images.ui_image(1, decoded);

    CHECK(!images.has_pcsx2_replacement(plain) && images.image(plain).width == 32);
    const TextureHandle packed = images.ui_image(2, decoded, &source);

    CHECK(images.has_pcsx2_replacement(packed));
    CHECK(images.image(packed).width == 4);
    CHECK(images.image(packed).texel(3, 3) == rgba(255, 0, 0, 64));
    CHECK(images.ui_image(2, decoded, &source) == packed);
    // The same indices sent as the top byte of 32-bit words have a name of their own.
    Rgba8Image image(32, 16);

    CHECK(!pcsx2_pack::replace_indexed8(image, indices, palette, AlphaScale::Gs, true));
}

// A native 2D image a built-in painted (the key prompts, sharp_cells.h) is drawn from its sharper
// picture, so a key stays sharp on a big screen; an image no page matches is drawn as it is.
void test_ui_image_sharp() {
    const Rgba8Image decoded(16, 8);
    sharp_cells::Cell cell;

    cell.w = 4;
    cell.h = 4;
    cell.rgb.assign(4u * 4u * 3u, 0);
    cell.sharp.assign(8u * 8u * 3u, 200);
    cell.game.assign(4u * 4u * 4u, 0);
    sharp_cells::set({sharp_cells::Page{16, 8, 2, {cell}, nullptr, nullptr, nullptr}});
    TexturePool images;
    const TextureHandle painted = images.ui_image(77, decoded);

    CHECK(images.has_mipmaps(painted));
    sharp_cells::set({});
    CHECK(!images.has_mipmaps(images.ui_image(78, decoded)));
}

// A level's picture is the cache's own, found again without a copy; `image` is the replaced
// texture.
void check_level_picture(
    const PackIndices& indices, const PackPalette& palette, const Rgba8Image& image
) {
    const auto picture = pcsx2_pack::find_indexed8(32, 16, indices, palette).image;

    CHECK(picture != nullptr && picture->width == 4 && picture->texel(3, 3) == image.texel(3, 3));
    CHECK(pcsx2_pack::find_indexed8(32, 16, indices, palette).image == picture);
    CHECK(!pcsx2_pack::find_indexed8(16, 16, indices, palette));

    // The pool draws the picture and keeps the original texels for the CPU.
    TexturePool images;
    const TextureHandle level = images.add(Rgba8Image(32, 16), AlphaScale::Full, "level");

    images.set_drawn_picture(level, picture);
    CHECK(images.image(level).width == 32);
}

// Waits up to five seconds for the background reader to change ready_version() from `seen`;
// returns whether it did.
bool wait_ready(std::uint64_t seen) {
    // Wait up to five seconds for the background reader to finish.
    for (int i = 0; i < 500 && pcsx2_pack::ready_version() == seen; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return pcsx2_pack::ready_version() != seen;
}

// A 2D image drawn as the original while its picture loads is made again once it is ready.
void check_ui_image_loaded_later(
    const std::filesystem::path& folder, const PackIndices& indices, const PackPalette& palette
) {
    pcsx2_pack::configure(folder, nullptr);
    TexturePool images;
    const Rgba8Image decoded(32, 16);
    UiIndexed source;

    source.indices.assign(indices.begin(), indices.end());
    source.palette.assign(palette.begin(), palette.end());
    const std::uint64_t before = pcsx2_pack::ready_version();
    const TextureHandle first = images.ui_image(5, decoded, &source);

    CHECK(!images.has_pcsx2_replacement(first) && images.image(first).width == 32);
    CHECK(wait_ready(before));
    images.end_frame();
    const TextureHandle second = images.ui_image(5, decoded, &source);

    CHECK(second != first && images.has_pcsx2_replacement(second));
    CHECK(images.image(second).width == 4);
}

// Loading in the background: a picture the cache lacks shows as the original until it is read,
// and ready_version() changes when it is there.
void check_background_loading(
    const std::filesystem::path& folder, const PackIndices& indices, const PackPalette& palette
) {
    pcsx2_pack::set_loading(true, false);
    pcsx2_pack::configure(folder, nullptr);
    bool pending = false;
    Rgba8Image image(32, 16);
    const std::uint64_t seen = pcsx2_pack::ready_version();

    CHECK(
        !pcsx2_pack::replace_indexed8(image, indices, palette, AlphaScale::Full, false, &pending)
    );
    CHECK(pending && image.width == 32);
    CHECK(wait_ready(seen));
    pending = false;
    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette, AlphaScale::Full, false, &pending));
    CHECK(!pending && image.width == 4);
    check_ui_image_loaded_later(folder, indices, palette);
    // Off, a picture is read at once.
    pcsx2_pack::set_loading(false, false);
    pcsx2_pack::configure(folder, nullptr);
    pending = false;
    image = Rgba8Image(32, 16);
    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette, AlphaScale::Full, false, &pending));
    CHECK(!pending && image.width == 4);
    pcsx2_pack::set_loading(true, false);
}

// The 33 x 16 region an old-style cropped name covers: the texture and one column past it.
using CropRegion = std::array<std::uint8_t, std::size_t{33} * 16>;

// Returns the 33 x 16 region the cropped name covers, one column past the texture.
CropRegion crop_region() {
    CropRegion extended{};

    // The 33 x 16 region the cropped name covers, one column past the texture.
    for (std::size_t y = 0; y < 16; ++y) {
        // Each texel of the row.
        for (std::size_t x = 0; x < 33; ++x) {
            extended[y * 33 + x] = static_cast<std::uint8_t>(x * 13 + y * 29);
        }
    }

    return extended;
}

// Returns `palette` as a 32-bit CLUT, each entry where the CSM1 order puts it.
std::vector<std::uint8_t> csm1_clut(const PackPalette& palette) {
    std::vector<std::uint8_t> clut(1024);

    // Each palette entry where the CSM1 order puts it.
    for (std::size_t i = 0; i < palette.size(); ++i) {
        const auto offset = csm1_position(static_cast<std::uint32_t>(i)) * 4;

        // The entry's four bytes, lowest first.
        for (int byte = 0; byte < 4; ++byte) {
            clut[offset + byte] = static_cast<std::uint8_t>(palette[i] >> (byte * 8));
        }
    }

    return clut;
}

// The right column comes from a different GS upload. Changing it must
// invalidate the cached crop, even though the atlas and CLUT are unchanged.
void check_crop_upload_change(
    gs::Tex0 tex0, const CropRegion& extended, const PackPalette& palette
) {
    TexturePool pool;

    tex0.tbp0 = 0x100;
    tex0.tbw = 2;
    tex0.cbp = 0x180;
    std::vector<std::uint8_t> base(std::size_t{32} * 16);
    std::vector<std::uint8_t> neighbour(std::size_t{16} * 16);

    // The texture's 32 columns, then the extra column from the neighbouring upload.
    for (std::size_t y = 0; y < 16; ++y) {
        std::copy_n(extended.data() + y * 33, 32, base.data() + y * 32);
        neighbour[y * 16] = extended[y * 33 + 32];
    }

    const auto block = static_cast<std::uint32_t>(
        swizzle::nibble_address(tex0.psm, 32, 0, tex0.tbp0, tex0.tbw) / 512
    );
    pool.upload({tex0.tbp0, 2, tex0.psm, 0, 0, 32, 16, std::move(base)});
    pool.upload({tex0.cbp, 1, gs::kPsmct32, 0, 0, 16, 16, csm1_clut(palette)});
    pool.upload({block, 2, tex0.psm, 0, 0, 16, 16, neighbour});
    const auto first = pool.resolve(tex0, kTexa);

    CHECK(pool.has_cropped_replacement(first));
    CHECK(pool.has_pcsx2_replacement(first));
    CHECK(pool.image(first).texel(65, 9) == rgba(255, 0, 0, 64));
    CHECK(pool.uv_scale(first)[0] == 32.0f / 33.0f);
    ++neighbour[std::size_t{3} * 16];
    pool.upload({block, 2, tex0.psm, 0, 0, 16, 16, std::move(neighbour)});
    const auto changed = pool.resolve(tex0, kTexa);

    CHECK(changed != first && !pool.has_cropped_replacement(changed));
    CHECK(!pool.has_pcsx2_replacement(changed));
}

// An old-style cropped name has two exclusive ranges packed into the region word: the atlas it
// makes, made again the same, and dropped when a neighbouring upload changes.
void check_cropped_name(
    const std::filesystem::path& folder,
    const std::filesystem::path& file,
    const PackPalette& palette
) {
    namespace fs = std::filesystem;
    // An old-style cropped name has two exclusive ranges packed into the region word.
    const auto crop = folder / "b5f0fd28a2874ea1-5d0d9d5be530f11a-r500030021001f-00005153.dds";

    fs::copy_file(file, crop, fs::copy_options::overwrite_existing);
    pcsx2_pack::configure(folder, nullptr);
    gs::Tex0 tex0{};

    tex0.psm = gs::kPsmt8;
    tex0.tw = 5;
    tex0.th = 4;
    CropRegion extended = crop_region();
    Rgba8Image image(32, 16);

    image.set_texel(0, 0, rgba(1, 2, 3, 128));
    const auto extent = pcsx2_pack::crop_extent(tex0, palette);

    CHECK(extent[0] == 33 && extent[1] == 16);
    ++extended[3 * 33 + 32];
    CHECK(!pcsx2_pack::replace_crops(image, tex0, extended, palette, extent));
    --extended[3 * 33 + 32];
    CHECK(pcsx2_pack::replace_crops(image, tex0, extended, palette, extent));
    CHECK(image.width == 66 && image.height == 32);
    CHECK(image.texel(62, 6) == rgba(255, 0, 0, 64));
    CHECK(image.texel(65, 9) == rgba(255, 0, 0, 64));
    CHECK(image.texel(1, 1) == rgba(1, 2, 3, 128));
    CHECK(image.texel(61, 6) == 0);
    // The same texture again is the atlas composed before, texel for texel.
    const Rgba8Image composed = image;

    image = Rgba8Image(32, 16);
    image.set_texel(0, 0, rgba(1, 2, 3, 128));
    CHECK(pcsx2_pack::replace_crops(image, tex0, extended, palette, extent));
    CHECK(image.width == composed.width && image.pixels == composed.pixels);
    check_crop_upload_change(tex0, extended, palette);
    pcsx2_pack::configure({}, nullptr);
    fs::remove(crop);
}

// Checks that a PCSX2 pack's DDS replaces an indexed texture by its hashes, in the pool, in the
// background and as cropped parts of an atlas.
void test_pcsx2_texture_pack() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / u8"openrac_pcsx2_texture_test_中文";
    const auto folder = root / "SCUS-97199" / "replacements";

    fs::create_directories(folder);

    // A solid red BC3 block in a legacy PCSX2 filename (bit 14 was TCC).
    const Dds dds = red_bc3_dds();
    const auto file = folder / "afe99bfcb9620477-5d0d9d5be530f11a-00005153.dds";

    write_dds(file, dds);

    // Two different GS blocks and a raw palette. The filename's hashes were calculated
    // independently over the swizzled bytes and the unscaled palette.
    const PackIndices indices = pack_indices();
    PackPalette palette = pack_palette();
    Rgba8Image image(32, 16);

    pcsx2_pack::configure({}, nullptr);
    CHECK(!pcsx2_pack::replace_indexed8(image, indices, palette));

    pcsx2_pack::configure(folder, nullptr);
    ++palette[0];
    CHECK(!pcsx2_pack::replace_indexed8(image, indices, palette));
    --palette[0];
    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette, AlphaScale::Gs));
    CHECK(image.width == 4 && image.height == 4 && image.texel(3, 3) == rgba(255, 0, 0, 64));
    image = Rgba8Image(32, 16);
    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette));
    CHECK(image.texel(3, 3) == rgba(255, 0, 0, 128));
    check_ui_image(indices, palette);
    fs::remove(file);
    image = Rgba8Image(32, 16);
    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette));
    CHECK(image.texel(3, 3) == rgba(255, 0, 0, 128));
    write_dds(file, dds);
    // Reopening an explicitly selected external folder keeps its replacement available.
    pcsx2_pack::configure(folder, nullptr);
    image = Rgba8Image(32, 16);
    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette));
    CHECK(image.texel(3, 3) == rgba(255, 0, 0, 128));
    check_level_picture(indices, palette, image);
    check_background_loading(folder, indices, palette);
    // Clearing the selection disables replacements even while the pack remains on disk.
    pcsx2_pack::configure({}, nullptr);
    CHECK(!pcsx2_pack::enabled());
    check_cropped_name(folder, file, palette);
    fs::remove(file);
    fs::remove(folder);
    fs::remove(folder.parent_path());
    fs::remove(root);
}

// A DDS header for a `width` x `height` picture in `fourcc` with `levels` mip levels.
std::vector<std::uint8_t> dds_header(int width, int height, const char* fourcc, int levels) {
    std::vector<std::uint8_t> dds(128);

    const auto put = [&](std::size_t at, std::uint32_t value) {
        // The value's four bytes, lowest first.
        for (int b = 0; b < 4; ++b) {
            dds[at + b] = static_cast<std::uint8_t>(value >> (8 * b));
        }
    };
    std::copy_n("DDS ", 4, dds.begin());
    put(4, 124);
    put(8, 0x20000);  // DDSD_MIPMAPCOUNT
    put(12, static_cast<std::uint32_t>(height));
    put(16, static_cast<std::uint32_t>(width));
    put(28, static_cast<std::uint32_t>(levels));
    put(76, 32);
    put(80, 4);  // DDPF_FOURCC
    std::copy_n(fourcc, 4, dds.begin() + 84);

    return dds;
}

// A solid red DXT5 block whose alpha is `alpha` everywhere (both end values, index 0).
std::array<std::uint8_t, 16> red_dxt5(std::uint8_t alpha) {
    return {alpha, alpha, 0, 0, 0, 0, 0, 0, 0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0};
}

// Writes to `file` an 8 x 8 DDS of `levels` levels in `fourcc`, its blocks `data`.
void write_dds_file(
    const std::filesystem::path& file,
    const char* fourcc,
    int levels,
    const std::vector<std::uint8_t>& data
) {
    auto dds = dds_header(8, 8, fourcc, levels);

    dds.insert(dds.end(), data.begin(), data.end());
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(dds.data()), static_cast<std::streamsize>(dds.size()));
}

// 8x8 down to 1x1: four blocks, then one block for each of the three smaller levels.
std::vector<std::uint8_t> dxt5_chain(std::uint8_t alpha) {
    std::vector<std::uint8_t> data;

    // Four blocks for 8 x 8, then one each for 4 x 4, 2 x 2 and 1 x 1.
    for (int n = 0; n < 7; ++n) {
        const auto block = red_dxt5(alpha);

        data.insert(data.end(), block.begin(), block.end());
    }

    return data;
}

// Returns seven red DXT3 blocks whose four-bit alpha is 8.
std::vector<std::uint8_t> dxt3_chain() {
    std::vector<std::uint8_t> dxt3;

    // Seven blocks, as for DXT5.
    for (int n = 0; n < 7; ++n) {
        const std::array<std::uint8_t, 16> block{
            0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0
        };
        dxt3.insert(dxt3.end(), block.begin(), block.end());
    }

    return dxt3;
}

// Returns seven three-colour DXT1 blocks, index 3 see-through.
std::vector<std::uint8_t> dxt1_chain() {
    std::vector<std::uint8_t> dxt1;

    // Seven blocks, as for DXT5.
    for (int n = 0; n < 7; ++n) {
        const std::array<std::uint8_t, 8> block{0x00, 0x00, 0x00, 0xf8, 0xff, 0, 0, 0};

        dxt1.insert(dxt1.end(), block.begin(), block.end());
    }

    return dxt1;
}

// Blocks, all four levels, alpha 64 doubled to 128 in the blocks; the GS scale keeps 64.
void check_dxt5_blocks(const PackIndices& indices, const PackPalette& palette) {
    const auto picture = pcsx2_pack::find_indexed8(32, 16, indices, palette);

    CHECK(picture.image == nullptr && picture.blocks != nullptr);
    CHECK(picture.blocks->format == BlockFormat::Bc3 && picture.blocks->levels.size() == 4);
    CHECK(picture.blocks->levels[0].size() == 64 && picture.blocks->levels[3].size() == 16);
    CHECK(pcsx2_pack::decode_blocks(*picture.blocks).texel(7, 7) == rgba(255, 0, 0, 128));
    // The cache counts the blocks it holds, under a limit of at least the phone floor.
    const auto cache = pcsx2_pack::cache_stats();

    CHECK(cache.pictures == 1 && cache.bytes == picture.blocks->bytes() && cache.read == 1);
    CHECK(cache.limit >= std::size_t{256} << 20);
    CHECK(pcsx2_pack::has_alpha_below(*picture.blocks, 250));
    const auto gs = pcsx2_pack::find_indexed8(32, 16, indices, palette, AlphaScale::Gs);

    CHECK(gs.blocks != nullptr && gs.blocks->levels[0][0] == 64);
    // A caller that changes texels gets them decoded from the blocks.
    Rgba8Image image(32, 16);

    CHECK(pcsx2_pack::replace_indexed8(image, indices, palette));
    CHECK(image.width == 8 && image.texel(0, 0) == rgba(255, 0, 0, 128));
}

// A 2D image draws the blocks and keeps the game's texels: nothing is decoded or copied.
void check_ui_image_blocks(const PackIndices& indices, const PackPalette& palette) {
    TexturePool images;
    UiIndexed source;

    source.indices.assign(indices.begin(), indices.end());
    source.palette.assign(palette.begin(), palette.end());
    const TextureHandle packed = images.ui_image(3, Rgba8Image(32, 16), &source);

    CHECK(images.has_pcsx2_replacement(packed) && images.image(packed).width == 32);
}

// An end value above 128 cannot be doubled in the block: decoded, and clamped at 255.
void check_dxt5_clamped(const PackIndices& indices, const PackPalette& palette) {
    const auto picture = pcsx2_pack::find_indexed8(32, 16, indices, palette);

    CHECK(picture.blocks == nullptr && picture.image != nullptr);
    CHECK(picture.image->texel(0, 0) == rgba(255, 0, 0, 255));
}

// One level alone: drawn as blocks by an upload, which has one level anyway; decoded for a
// level texture, whose chain cannot be made from blocks.
void check_dxt5_one_level(const PackIndices& indices, const PackPalette& palette) {
    gs::Tex0 tex0{};

    tex0.psm = gs::kPsmt8;
    tex0.tw = 5;
    tex0.th = 4;
    const auto drawn = pcsx2_pack::find_drawn(tex0, indices, palette, AlphaScale::Gs);

    CHECK(drawn.blocks != nullptr && drawn.blocks->levels.size() == 1);
    const auto level = pcsx2_pack::find_indexed8(32, 16, indices, palette);

    CHECK(level.blocks == nullptr && level.image != nullptr);
    CHECK(level.image->texel(0, 0) == rgba(255, 0, 0, 128));
}

// DXT3: four-bit alpha 8 doubles to 15 (255), the same as the decoded texels' doubling.
void check_dxt3_blocks(const PackIndices& indices, const PackPalette& palette) {
    const auto picture = pcsx2_pack::find_indexed8(32, 16, indices, palette);

    CHECK(picture.blocks != nullptr && picture.blocks->format == BlockFormat::Bc2);
    CHECK(pcsx2_pack::decode_blocks(*picture.blocks).texel(1, 1) == rgba(255, 0, 0, 255));
    CHECK(!pcsx2_pack::has_alpha_below(*picture.blocks, 250));
}

// A GPU without BC1 to BC3: the same file is decoded to texels.
void check_dxt3_decoded(const PackIndices& indices, const PackPalette& palette) {
    const auto picture = pcsx2_pack::find_indexed8(32, 16, indices, palette);

    CHECK(picture.blocks == nullptr && picture.image != nullptr);
    CHECK(picture.image->texel(1, 1) == rgba(255, 0, 0, 255));
}

// DXT1: 8 bytes a block; a three-colour block's index 3 is see-through.
void check_dxt1_blocks(const PackIndices& indices, const PackPalette& palette) {
    const auto picture = pcsx2_pack::find_indexed8(32, 16, indices, palette);

    CHECK(picture.blocks != nullptr && picture.blocks->format == BlockFormat::Bc1);
    CHECK(picture.blocks->levels[0].size() == 32);
    CHECK(pcsx2_pack::has_alpha_below(*picture.blocks, 250));
    const auto decoded = pcsx2_pack::decode_blocks(*picture.blocks);

    CHECK(decoded.texel(0, 0) == 0 && decoded.texel(0, 1) == rgba(0, 0, 0, 255));

    // The pool draws the blocks and keeps the original texels for the CPU.
    TexturePool images;
    const TextureHandle level = images.add(Rgba8Image(32, 16), AlphaScale::Full, "level", true);

    images.set_drawn_blocks(level, picture.blocks);
    CHECK(images.image(level).width == 32);
}

// The pack's cache gives way when the system has little memory left, down to its floor.
void test_pcsx2_memory_limit() {
    constexpr std::uint64_t kGigabyte = std::uint64_t{1} << 30;
    constexpr std::size_t kLimit = std::size_t{3} << 30;

    // Plenty left: the whole limit.
    CHECK(pcsx2_pack::memory_limit(0, kLimit, 8 * kGigabyte) == kLimit);
    // 2 GB stay available: of 3 GB left and 1 GB held, 2 GB may be held.
    CHECK(pcsx2_pack::memory_limit(kGigabyte, kLimit, 3 * kGigabyte) == 2 * kGigabyte);
    // Next to nothing left: the floor (256 MB on Android, 512 MB elsewhere).
    const std::size_t floor = pcsx2_pack::memory_limit(kGigabyte, kLimit, 1);

    CHECK(floor > 0 && floor <= kGigabyte / 2);
    // A limit under the floor stays.
    CHECK(pcsx2_pack::memory_limit(0, 1, 1) == 1);
}

// A PCSX2 pack's DDS with mip levels is kept as its blocks when the GPU takes them, with the
// alpha doubled inside the blocks; else, or when the blocks cannot hold the doubled alpha, it is
// decoded as before.
void test_pcsx2_dds_blocks() {
    namespace fs = std::filesystem;
    const auto folder = fs::temp_directory_path() / "openrac_pcsx2_dds_blocks_test";

    fs::create_directories(folder);
    const auto file = folder / "afe99bfcb9620477-5d0d9d5be530f11a-00005153.dds";

    // The same indices and palette as pcsx2_texture_pack(), whose hashes the file name holds.
    const PackIndices indices = pack_indices();
    const PackPalette palette = pack_palette();

    write_dds_file(file, "DXT5", 4, dxt5_chain(64));
    pcsx2_pack::take_blocks(true);
    pcsx2_pack::configure(folder, nullptr);
    check_dxt5_blocks(indices, palette);
    check_ui_image_blocks(indices, palette);

    // An end value above 128 cannot be doubled in the block: decoded, and clamped at 255.
    write_dds_file(file, "DXT5", 4, dxt5_chain(200));
    pcsx2_pack::configure(folder, nullptr);
    check_dxt5_clamped(indices, palette);

    // One level alone: drawn as blocks by an upload, which has one level anyway; decoded for a
    // level texture, whose chain cannot be made from blocks.
    write_dds_file(file, "DXT5", 1, dxt5_chain(64));
    pcsx2_pack::configure(folder, nullptr);
    check_dxt5_one_level(indices, palette);

    // DXT3: four-bit alpha 8 doubles to 15 (255), the same as the decoded texels' doubling.
    write_dds_file(file, "DXT3", 4, dxt3_chain());
    pcsx2_pack::configure(folder, nullptr);
    check_dxt3_blocks(indices, palette);

    // A GPU without BC1 to BC3: the same file is decoded to texels.
    pcsx2_pack::take_blocks(false);
    check_dxt3_decoded(indices, palette);

    // DXT1: 8 bytes a block; a three-colour block's index 3 is see-through.
    pcsx2_pack::take_blocks(true);
    write_dds_file(file, "DXT1", 4, dxt1_chain());
    pcsx2_pack::configure(folder, nullptr);
    check_dxt1_blocks(indices, palette);

    pcsx2_pack::take_blocks(false);
    pcsx2_pack::configure({}, nullptr);
    fs::remove(file);
    fs::remove(folder);
}

// The GS's 32-bit block: texel (x, y) is word kColumn32[y][x] of the block's 64 (documented:
// GS User's Manual, PSMCT32 block layout).
constexpr std::array<std::array<std::uint8_t, 8>, 8> kColumn32{{
    {0, 1, 4, 5, 8, 9, 12, 13},
    {2, 3, 6, 7, 10, 11, 14, 15},
    {16, 17, 20, 21, 24, 25, 28, 29},
    {18, 19, 22, 23, 26, 27, 30, 31},
    {32, 33, 36, 37, 40, 41, 44, 45},
    {34, 35, 38, 39, 42, 43, 46, 47},
    {48, 49, 52, 53, 56, 57, 60, 61},
    {50, 51, 54, 55, 58, 59, 62, 63},
}};

// Writes into `folder` a 4 x 4 DDS of one red DXT5 block, named `name`.
void write_red_dds(const std::filesystem::path& folder, const std::string& name) {
    auto dds = dds_header(4, 4, "DXT5", 1);
    const auto block = red_dxt5(64);

    dds.insert(dds.end(), block.begin(), block.end());
    std::ofstream(folder / (name + ".dds"), std::ios::binary)
        .write(reinterpret_cast<const char*>(dds.data()), static_cast<std::streamsize>(dds.size()));
}

// Writes into `folder` the picture of a 32-bit 8 x 8 texture, named by its GS block; returns the
// texture's raster.
std::vector<std::uint8_t> write_ct32_pack(const std::filesystem::path& folder) {
    // A 32-bit 8x8 texture is one GS block, hashed as memory holds it.
    std::vector<std::uint8_t> ct32(std::size_t{8} * 8 * 4);
    std::array<std::uint8_t, 256> block{};

    // Each texel goes to its place in the raster and in the block.
    for (int y = 0; y < 8; ++y) {
        // Across the row.
        for (int x = 0; x < 8; ++x) {
            const auto n = static_cast<std::size_t>(y) * 8 + x;

            const std::array<std::uint8_t, 4> texel{
                static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(n * 3), 7, 0x80
            };
            std::copy(
                texel.begin(), texel.end(), ct32.begin() + static_cast<std::ptrdiff_t>(n * 4)
            );
            std::copy(
                texel.begin(),
                texel.end(),
                block.begin() + static_cast<std::ptrdiff_t>(kColumn32[y][x]) * 4
            );
        }
    }

    write_red_dds(folder, std::format("{:x}-00000cc0", XXH3_64bits(block.data(), block.size())));

    return ct32;
}

// Writes into `folder` the picture of a 16-bit 4 x 4 texture expanded with TEXA 0x40, AEM and
// 0x7f; returns the texture's raster.
std::vector<std::uint8_t> write_ct16_pack(const std::filesystem::path& folder) {
    // A 16-bit 4x4 texture is expanded to RGBA8 with TEXA, which its name holds.
    const std::array<std::uint16_t, 16> ct16{
        0x0000,
        0x801f,
        0x03e0,
        0x7c00,
        0x8000,
        0x1234,
        0xffff,
        0x0001,
        0x0000,
        0x801f,
        0x03e0,
        0x7c00,
        0x8000,
        0x1234,
        0xffff,
        0x0001
    };
    std::vector<std::uint8_t> raster16;
    std::vector<std::uint8_t> expanded16;

    // Each texel as the raster holds it, and as PCSX2 expands it.
    for (const std::uint16_t c : ct16) {
        raster16.push_back(static_cast<std::uint8_t>(c));
        raster16.push_back(static_cast<std::uint8_t>(c >> 8));
        // TA1 for a set alpha bit, else TA0; AEM clears it for a texel that is all zero.
        std::uint8_t alpha = (c & 0x8000) != 0 ? 0x7f : 0x40;

        // AEM makes an all-zero texel see-through.
        if (c == 0) {
            alpha = 0;
        }

        // Red, green, blue, then alpha.
        for (const std::uint8_t byte :
             {static_cast<std::uint8_t>((c & 31) << 3),
              static_cast<std::uint8_t>(((c >> 5) & 31) << 3),
              static_cast<std::uint8_t>(((c >> 10) & 31) << 3),
              alpha}) {
            expanded16.push_back(byte);
        }
    }

    const std::uint32_t bits16 =
        0x02 | (2 << 6) | (2 << 10) | (0x40u << 15) | (1u << 23) | (0x7fu << 24);
    write_red_dds(
        folder,
        std::format("{:x}-{:08x}", XXH3_64bits(expanded16.data(), expanded16.size()), bits16)
    );

    return raster16;
}

// A 4-bit texture as the GS holds it, two indices a byte, and its palette.
struct Indexed4 {
    std::vector<std::uint8_t> nibbles;        // the indices, the first in the low nibble
    std::array<std::uint32_t, 16> palette{};  // its 16 colours
};

// Writes into `folder` the picture of a 4-bit 8 x 8 texture; returns the texture.
Indexed4 write_t4_pack(const std::filesystem::path& folder) {
    // A 4-bit 8x8 texture, smaller than its 32x16 block, hashes one index byte a texel.
    std::vector<std::uint8_t> nibbles(32);
    std::vector<std::uint8_t> indices4(64);

    // Two indices a byte, the first in the low nibble.
    for (std::size_t n = 0; n < indices4.size(); ++n) {
        indices4[n] = static_cast<std::uint8_t>((n * 5) & 15);
        nibbles[n / 2] |= static_cast<std::uint8_t>(indices4[n] << ((n & 1) * 4));
    }

    std::array<std::uint32_t, 16> palette16{};

    // Any 16 colours.
    for (std::size_t i = 0; i < palette16.size(); ++i) {
        palette16[i] = 0x80000000u + static_cast<std::uint32_t>(i * 0x010203);
    }

    write_red_dds(
        folder,
        std::format(
            "{:x}-{:x}-00000cd4",
            XXH3_64bits(indices4.data(), indices4.size()),
            XXH3_64bits(palette16.data(), sizeof(palette16))
        )
    );

    return {nibbles, palette16};
}

// Writes into `folder` the picture of columns 4 to 11 of a 32-bit 16 x 16 texture; returns the
// whole texture's raster.
std::vector<std::uint8_t> write_region_pack(const std::filesystem::path& folder) {
    // Columns 4 to 11 of a 32-bit 16x16 texture, by REGION_CLAMP: named by the region's size.
    std::vector<std::uint8_t> ct32_16(std::size_t{16} * 16 * 4);
    std::vector<std::uint8_t> region_rows;

    // The whole texture, and the region's columns row by row.
    for (std::size_t n = 0; n < 256; ++n) {
        const std::array<std::uint8_t, 4> texel{
            static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(n >> 2), 9, 0x80
        };
        std::copy(texel.begin(), texel.end(), ct32_16.begin() + static_cast<std::ptrdiff_t>(n * 4));

        // Columns 4 to 11 are the region's.
        if (n % 16 >= 4 && n % 16 < 12) {
            region_rows.insert(region_rows.end(), texel.begin(), texel.end());
        }
    }

    write_red_dds(
        folder,
        std::format("{:x}-r8x0-00001100", XXH3_64bits(region_rows.data(), region_rows.size()))
    );

    return ct32_16;
}

// The region: found for that CLAMP only, and put over its columns of the whole texture `ct32_16`.
void check_region(const std::vector<std::uint8_t>& ct32_16) {
    gs::Tex0 tex0{};

    tex0.psm = gs::kPsmct32;
    tex0.tw = tex0.th = 4;
    gs::Clamp clamp{};

    clamp.wms = gs::Wrap::RegionClamp;
    clamp.minu = 4;
    clamp.maxu = 11;
    const auto region = pcsx2_pack::source_region(tex0, clamp);

    CHECK(region.has_x && !region.has_y && region.left == 4 && region.right == 12);
    CHECK(pcsx2_pack::may_have_region(tex0, {}, region));
    Rgba8Image image = convert(ct32_16, tex0.psm, 16, 16, {}, {}, AlphaScale::Gs);
    const std::uint32_t corner = image.texel(0, 0);

    CHECK(pcsx2_pack::replace_region(image, tex0, {}, ct32_16, {}, region));
    CHECK(image.width == 16 && image.texel(0, 0) == corner && image.texel(4, 0) != corner);
    clamp.maxu = 10;
    CHECK(!pcsx2_pack::may_have_region(tex0, {}, pcsx2_pack::source_region(tex0, clamp)));
}

// PCSX2 names colour, 4-bit and region textures too: each hash below is worked out here as PCSX2
// does it (whole blocks, or texels expanded row by row), not with the port's code.
void test_pcsx2_other_formats() {
    namespace fs = std::filesystem;
    const auto folder = fs::temp_directory_path() / "openrac_pcsx2_other_formats_test";

    fs::remove_all(folder);
    fs::create_directories(folder);
    std::vector<std::uint8_t> ct32 = write_ct32_pack(folder);
    // A 16-bit 4x4 texture is expanded to RGBA8 with TEXA, which its name holds.
    const gs::Texa texa{0x40, true, 0x7f};
    const std::vector<std::uint8_t> raster16 = write_ct16_pack(folder);
    const Indexed4 t4 = write_t4_pack(folder);
    const std::vector<std::uint8_t> ct32_16 = write_region_pack(folder);

    pcsx2_pack::take_blocks(false);
    pcsx2_pack::configure(folder, nullptr);
    gs::Tex0 tex0{};

    tex0.psm = gs::kPsmct32;
    tex0.tw = tex0.th = 3;
    CHECK(pcsx2_pack::find_drawn(tex0, ct32, {}, AlphaScale::Gs));
    ++ct32[5];
    CHECK(!pcsx2_pack::find_drawn(tex0, ct32, {}, AlphaScale::Gs));

    // The 16-bit picture needs the same TEXA.
    tex0.psm = gs::kPsmct16;
    tex0.tw = tex0.th = 2;
    CHECK(pcsx2_pack::find_drawn(tex0, raster16, {}, AlphaScale::Gs, nullptr, texa));
    CHECK(
        !pcsx2_pack::find_drawn(tex0, raster16, {}, AlphaScale::Gs, nullptr, {0x40, false, 0x7f})
    );

    tex0.psm = gs::kPsmt4;
    tex0.tw = tex0.th = 3;
    CHECK(pcsx2_pack::find_drawn(tex0, t4.nibbles, t4.palette, AlphaScale::Gs));

    check_region(ct32_16);

    pcsx2_pack::configure({}, nullptr);
    fs::remove_all(folder);
}

// Checks that each direct colour format converts to RGBA8 with TEXA's alpha and the GS scale.
void test_direct_colour() {
    // PSMCT32: R, G, B, A bytes.
    const std::vector<std::uint8_t> ct32 = {1, 2, 3, 0x80, 4, 5, 6, 0x40};
    const Rgba8Image a = convert_ct32(ct32, 2, 1, AlphaScale::Gs);

    CHECK(a.texel(0, 0) == rgba(1, 2, 3, 0x80));
    CHECK(a.texel(1, 0) == rgba(4, 5, 6, 0x40));
    const Rgba8Image full = convert_ct32(ct32, 2, 1, AlphaScale::Full);

    CHECK(full.texel(0, 0) == rgba(1, 2, 3, 0xFF));  // 0x80 doubles to 0x100, clamped
    CHECK(full.texel(1, 0) == rgba(4, 5, 6, 0x80));

    // PSMCT24: three bytes, alpha from TEXA.TA0; with AEM black is clear.
    const std::vector<std::uint8_t> ct24 = {9, 8, 7, 0, 0, 0};
    const Rgba8Image b = convert_ct24(ct24, 2, 1, kTexa, AlphaScale::Gs);

    CHECK(b.texel(0, 0) == rgba(9, 8, 7, 0x10));
    CHECK(b.texel(1, 0) == rgba(0, 0, 0, 0x10));
    const Rgba8Image c = convert_ct24(ct24, 2, 1, {0x10, true, 0x70}, AlphaScale::Gs);

    CHECK(c.texel(1, 0) == rgba(0, 0, 0, 0));

    // PSMCT16: A1 B5 G5 R5, each channel shifted left 3.
    const std::uint16_t red_opaque = 0x801F;   // A=1, R=31
    const std::uint16_t green_clear = 0x03E0;  // A=0, G=31

    const std::vector<std::uint8_t> ct16 =
        {static_cast<std::uint8_t>(red_opaque & 0xFF),
         static_cast<std::uint8_t>(red_opaque >> 8),
         static_cast<std::uint8_t>(green_clear & 0xFF),
         static_cast<std::uint8_t>(green_clear >> 8),
         0,
         0};
    const Rgba8Image d = convert_ct16(ct16, 3, 1, kTexa, AlphaScale::Gs);

    CHECK(d.texel(0, 0) == rgba(0xF8, 0, 0, 0x70));  // TA1
    CHECK(d.texel(1, 0) == rgba(0, 0xF8, 0, 0x10));  // TA0
    CHECK(d.texel(2, 0) == rgba(0, 0, 0, 0x10));
    CHECK(convert_ct16(ct16, 3, 1, {0x10, true, 0x70}, AlphaScale::Gs).texel(2, 0) == 0u);
}

// A 16 x 16 CLUT image in CSM1 order: entry i at csm1_position(i).
std::vector<std::uint8_t> clut256() {
    std::vector<std::uint8_t> image(std::size_t{256} * 4);

    // Each entry's index as red and its complement as green.
    for (std::uint32_t i = 0; i < 256; ++i) {
        const std::uint32_t at = csm1_position(i) * 4;

        image[at] = static_cast<std::uint8_t>(i);
        image[at + 1] = static_cast<std::uint8_t>(255 - i);
        image[at + 2] = 7;
        image[at + 3] = 0x80;
    }

    return image;
}

// Checks that a CLUT is read in CSM1 order, whole and from inside a wider upload, in each format.
void test_palettes() {
    CHECK(csm1_position(0x08) == 0x10);
    CHECK(csm1_position(0x10) == 0x08);
    CHECK(csm1_position(0x18) == 0x18);
    CHECK(csm1_position(0xE7) == 0xE7);
    CHECK(csm1_position(0x2F) == 0x37);

    const std::vector<std::uint32_t> palette = clut_csm1(clut256(), gs::kPsmct32, 16, 256, kTexa);

    // Every entry is the colour clut256 stored for its index.
    for (std::uint32_t i = 0; i < 256; ++i) {
        CHECK(palette[i] == rgba(i, 255 - i, 7, 0x80));
    }

    // 16 entries: an 8 x 2 image in order, here inside a wider upload.
    std::vector<std::uint8_t> wide(std::size_t{16} * 2 * 4);

    // Each entry's place in the 8 x 2 image.
    for (std::uint32_t i = 0; i < 16; ++i) {
        const std::uint32_t at = ((i / 8) * 16 + i % 8) * 4;

        wide[at] = static_cast<std::uint8_t>(i * 10);
        wide[at + 3] = 0x80;
    }

    const auto small = clut_csm1(wide, gs::kPsmct32, 16, 16, kTexa);

    CHECK(small[9] == rgba(90, 0, 0, 0x80));
    // 16-bit CLUT entries.
    const std::vector<std::uint8_t> clut16 = {0x1F, 0x80, 0xE0, 0x03};
    const auto p16 = clut_csm1(clut16, gs::kPsmct16, 8, 16, kTexa);

    CHECK(p16[0] == rgba(0xF8, 0, 0, 0x70));
    CHECK(p16[1] == rgba(0, 0xF8, 0, 0x10));
}

// Checks that 8-bit and 4-bit indices pick their palette entries, and 4-bit ones nibble by nibble.
void test_indexed() {
    const auto palette = clut_csm1(clut256(), gs::kPsmct32, 16, 256, kTexa);
    const std::vector<std::uint8_t> t8 = {0, 1, 0x08, 0x10, 0xFF, 0x80};
    const Rgba8Image a = convert_t8(t8, 3, 2, palette, AlphaScale::Gs);

    CHECK(a.texel(2, 0) == rgba(8, 247, 7, 0x80));
    CHECK(a.texel(0, 1) == rgba(0x10, 0xEF, 7, 0x80));
    CHECK(a.texel(1, 1) == rgba(0xFF, 0, 7, 0x80));

    // PSMT4: the left texel in the low nibble.
    std::vector<std::uint32_t> p16(16);

    // Sixteen entries told apart by red.
    for (std::uint32_t i = 0; i < 16; ++i) {
        p16[i] = rgba(i, 0, 0, 0x80);
    }

    const std::vector<std::uint8_t> t4 = {0x21, 0x43};
    const Rgba8Image b = convert_t4(t4, 4, 1, p16, AlphaScale::Gs);

    CHECK(b.texel(0, 0) == rgba(1, 0, 0, 0x80));
    CHECK(b.texel(1, 0) == rgba(2, 0, 0, 0x80));
    CHECK(b.texel(3, 0) == rgba(4, 0, 0, 0x80));
    CHECK(palette_entries(gs::kPsmt8h) == 256);
    CHECK(palette_entries(gs::kPsmt4hh) == 16);
    CHECK(palette_entries(gs::kPsmct32) == 0);
    CHECK(image_bytes(gs::kPsmt4, 3, 3) == 5);
    CHECK(image_bytes(gs::kPsmct24, 2, 2) == 12);
}

// A pixel format and its page's size in pixels.
struct LayoutPage {
    // The pixel format.
    std::uint8_t psm;
    // The page's width in pixels.
    int width;
    // The page's height in pixels.
    int height;
};

// Checks that `page`'s format fills its page exactly once, every address inside it.
void check_page_filled(const LayoutPage& page) {
    using swizzle::nibble_address;
    std::set<std::uint64_t> seen;
    const int bits = gs::bits_per_pixel(page.psm) / 4;
    bool inside = true;

    // Every pixel of the page.
    for (int y = 0; y < page.height; ++y) {
        // Each pixel of the row.
        for (int x = 0; x < page.width; ++x) {
            const std::uint64_t a = nibble_address(page.psm, x, y, 0, 2);

            inside = inside && a < std::size_t{32} * 512;
            seen.insert(a / static_cast<std::uint64_t>(bits));
        }
    }

    CHECK(inside);
    CHECK(seen.size() == static_cast<std::size_t>(page.width * page.height));
}

// Checks facts of the chip's layout and that every format fills a page exactly once.
void check_layout_addresses() {
    using swizzle::nibble_address;
    // Facts of the chip's layout (the GS's public documentation):
    // PSMCT32: a page is 64 x 32, blocks of 8 x 8 numbered 0 1 4 5 16 17 20 21
    // along the top row; a block's first column holds rows 0 and 1.
    CHECK(nibble_address(gs::kPsmct32, 8, 0, 0, 1) == std::size_t{1} * 512);
    CHECK(nibble_address(gs::kPsmct32, 16, 0, 0, 1) == std::size_t{4} * 512);
    CHECK(nibble_address(gs::kPsmct32, 0, 8, 0, 1) == std::size_t{2} * 512);
    CHECK(nibble_address(gs::kPsmct32, 64, 0, 0, 2) == std::size_t{32} * 512);  // next page
    CHECK(nibble_address(gs::kPsmct32, 0, 32, 0, 1) == std::size_t{32} * 512);
    CHECK(nibble_address(gs::kPsmct32, 2, 0, 0, 1) == std::size_t{4} * 8);  // word 4
    CHECK(nibble_address(gs::kPsmct32, 0, 1, 0, 1) == std::size_t{2} * 8);  // word 2
    // PSMT8: 16 x 16 blocks; rows 2-3 of a column are the odd bytes,
    // shifted four words.
    CHECK(nibble_address(gs::kPsmt8, 0, 2, 0, 2) == std::size_t{33} * 2);
    CHECK(nibble_address(gs::kPsmt8, 8, 0, 0, 2) == std::size_t{2} * 2);
    CHECK(nibble_address(gs::kPsmt8, 0, 4, 0, 2) == std::size_t{96} * 2);
    // Base pointers add whole blocks.
    CHECK(
        nibble_address(gs::kPsmt4, 5, 7, 3, 2)
        == nibble_address(gs::kPsmt4, 5, 7, 0, 2) + std::size_t{3} * 512
    );

    // Each format with its page's size.
    for (const LayoutPage& page :
         {LayoutPage{gs::kPsmct32, 64, 32},
          LayoutPage{gs::kPsmct16, 64, 64},
          LayoutPage{gs::kPsmt8, 128, 64},
          LayoutPage{gs::kPsmt4, 128, 128}}) {
        check_page_filled(page);
    }
}

// Checks that an 8-bit texture uploaded as 32-bit pixels, a 4-bit one through 16-bit pixels and
// PSMT8H indices read back as they were.
void check_layout_reinterpret() {
    // An 8-bit texture uploaded as 32-bit pixels (half the width and height)
    // reads back unchanged, and a 32-bit rectangle is not its raster.
    const int w = 128;
    const int h = 64;
    std::vector<std::uint8_t> texture(static_cast<std::size_t>(w * h));

    // An 8-bit pattern that differs from row to row.
    for (std::size_t i = 0; i < texture.size(); ++i) {
        texture[i] = static_cast<std::uint8_t>((i * 7 + i / 128) & 0xFF);
    }

    const auto as32 = reinterpret(texture, gs::kPsmt8, w, h, 2, gs::kPsmct32, w / 2, h / 2, 1);

    CHECK(as32.size() == static_cast<std::size_t>(w * h));
    CHECK(as32 != texture);
    const auto back = reinterpret(as32, gs::kPsmct32, w / 2, h / 2, 1, gs::kPsmt8, w, h, 2);

    CHECK(back == texture);
    // The same for 4-bit through 16-bit.
    std::vector<std::uint8_t> t4(128 * 128 / 2);

    // A 4-bit pattern that differs in every byte.
    for (std::size_t i = 0; i < t4.size(); ++i) {
        t4[i] = static_cast<std::uint8_t>(i * 13);
    }

    const auto as16 = reinterpret(t4, gs::kPsmt4, 128, 128, 2, gs::kPsmct16, 64, 64, 1);

    CHECK(reinterpret(as16, gs::kPsmct16, 64, 64, 1, gs::kPsmt4, 128, 128, 2) == t4);
    // PSMT8H: indices in the top byte of 32-bit pixels.
    std::vector<std::uint8_t> ct32(std::size_t{4} * 4 * 4, 0);

    ct32[3] = 0xAB;          // pixel (0, 0)
    ct32[4 * 5 + 3] = 0xCD;  // pixel (1, 1)
    const auto t8h = reinterpret(ct32, gs::kPsmct32, 4, 4, 1, gs::kPsmt8h, 4, 4, 1);

    CHECK(t8h.size() == 16);
    CHECK(t8h[0] == 0xAB);
    CHECK(t8h[5] == 0xCD);
}

// Checks PSMZ24 against a 32-bit rectangle, read both ways.
void check_layout_z24() {
    // PSMZ24 is three bytes a pixel in its raster and the low three of a 32-bit slot, as PSMCT24:
    // a 32-bit rectangle read as one is exactly its raster (8 x 16 is 384 bytes, and the last pixel
    // writes no byte past it), and back again leaves the slots' top bytes empty.
    std::vector<std::uint8_t> z32(std::size_t{8} * 16 * 4);

    // Each pixel's three depth bytes vary, and its top byte is empty.
    for (std::size_t i = 0; i < z32.size(); ++i) {
        z32[i] = static_cast<std::uint8_t>(i % 4 == 3 ? 0 : i * 5 + 1);
    }

    const auto z24 = reinterpret(z32, gs::kPsmz32, 8, 16, 1, gs::kPsmz24, 8, 16, 1);

    CHECK(z24.size() == std::size_t{8} * 16 * 3);
    bool packed = true;

    // Every pixel of the rectangle.
    for (std::size_t p = 0; p < std::size_t{8} * 16; ++p) {
        // Its three depth bytes.
        for (std::size_t b = 0; b < 3; ++b) {
            packed = packed && z24[p * 3 + b] == z32[p * 4 + b];
        }
    }

    CHECK(packed);
    CHECK(reinterpret(z24, gs::kPsmz24, 8, 16, 1, gs::kPsmz32, 8, 16, 1) == z32);
}

// Checks the chip's layout: every format fills a page once, and a texture uploaded in another
// format reads back the same.
void test_layout() {
    check_layout_addresses();
    check_layout_reinterpret();
    check_layout_z24();
}

// Returns an upload of `w` x `h` pixels in `psm` at block `dbp`, its buffer as wide as it needs.
ImageUpload upload(
    std::uint32_t dbp,
    std::uint8_t psm,
    std::uint32_t w,
    std::uint32_t h,
    std::vector<std::uint8_t> data
) {
    ImageUpload u;

    u.dbp = dbp;
    u.dbw = std::max<std::uint32_t>(1, w / 64);
    u.dpsm = psm;
    u.width = w;
    u.height = h;
    u.data = std::move(data);

    return u;
}

// Returns the TEX0 of a `tw` x `th` (log 2) texture in `psm` at block `tbp`, its colour
// component on, with a 32-bit palette at `cbp`.
gs::Tex0 tex0(
    std::uint32_t tbp, std::uint8_t psm, std::uint32_t tw, std::uint32_t th, std::uint32_t cbp = 0
) {
    gs::Tex0 t{};

    t.tbp0 = tbp;
    t.tbw = 1;
    t.psm = psm;
    t.tw = tw;
    t.th = th;
    t.tcc = true;
    t.cbp = cbp;
    t.cpsm = gs::kPsmct32;

    return t;
}

// Checks an 8-bit texture with its CLUT elsewhere, sent as itself and as 32-bit pixels.
void check_pool_indexed(TexturePool& textures, const gs::Texa& texa) {
    // An 8-bit texture with its CLUT elsewhere.
    textures.upload(upload(0x200, gs::kPsmct32, 16, 16, clut256()));
    textures.upload(
        upload(0x300, gs::kPsmt8, 4, 4, {0, 8, 16, 255, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})
    );
    const TextureHandle d = textures.resolve(tex0(0x300, gs::kPsmt8, 2, 2, 0x200), texa);

    CHECK(textures.image(d).texel(1, 0) == rgba(8, 247, 7, 0x80));
    CHECK(textures.image(d).texel(3, 0) == rgba(255, 0, 7, 0x80));

    // The same 8-bit texture sent as 32-bit pixels (the swizzled case).
    std::vector<std::uint8_t> t8(std::size_t{128} * 64);

    // Each byte its index modulo a prime, so the pattern does not repeat with the rows.
    for (std::size_t i = 0; i < t8.size(); ++i) {
        t8[i] = static_cast<std::uint8_t>(i % 251);
    }

    textures.upload(upload(
        0x400,
        gs::kPsmct32,
        64,
        32,
        reinterpret(t8, gs::kPsmt8, 128, 64, 2, gs::kPsmct32, 64, 32, 1)
    ));
    gs::Tex0 swizzled = tex0(0x400, gs::kPsmt8, 7, 6, 0x200);

    swizzled.tbw = 2;
    const TextureHandle e = textures.resolve(swizzled, texa);

    CHECK(textures.image(e).width == 128);
    CHECK(
        textures.image(e).texel(5, 3)
        == rgba((3 * 128 + 5) % 251, 255 - (3 * 128 + 5) % 251, 7, 0x80)
    );
}

// Checks a 32-bit texture sent as itself, again, changed and asked larger; returns its last
// pixels.
std::vector<std::uint8_t> check_pool_direct(TexturePool& textures, const gs::Texa& texa) {
    // A 32-bit texture sent as itself.
    std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4);

    // Each byte its own index.
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<std::uint8_t>(i);
    }

    textures.upload(upload(0x100, gs::kPsmct32, 4, 4, pixels));
    const TextureHandle a = textures.resolve(tex0(0x100, gs::kPsmct32, 2, 2), texa);

    CHECK(a != textures.placeholder());
    CHECK(textures.image(a).width == 4 && textures.image(a).height == 4);
    CHECK(textures.image(a).texel(1, 0) == rgba(4, 5, 6, 7));
    CHECK(textures.alpha_scale(a) == AlphaScale::Gs);
    // Asked again, or sent again unchanged: the same conversion.
    CHECK(textures.resolve(tex0(0x100, gs::kPsmct32, 2, 2), texa) == a);
    textures.upload(upload(0x100, gs::kPsmct32, 4, 4, pixels));
    CHECK(textures.resolve(tex0(0x100, gs::kPsmct32, 2, 2), texa) == a);
    // Different pixels at the same base pointer: a new texture.
    pixels[4] = 99;
    textures.upload(upload(0x100, gs::kPsmct32, 4, 4, pixels));
    const TextureHandle b = textures.resolve(tex0(0x100, gs::kPsmct32, 2, 2), texa);

    CHECK(b != a);
    CHECK(textures.image(b).texel(1, 0) == rgba(99, 5, 6, 7));
    // A larger TEX0 than the upload pads with zero.
    const TextureHandle c = textures.resolve(tex0(0x100, gs::kPsmct32, 3, 3), texa);

    CHECK(textures.image(c).width == 8 && textures.image(c).texel(7, 7) == 0u);
    // A TEX0 beyond the chip's 1024-texel limit (a garbage register write) is
    // not converted: it would allocate gigabytes (and once threw bad_alloc).
    CHECK(textures.resolve(tex0(0x100, gs::kPsmct32, 15, 14), texa) == textures.placeholder());
    CHECK(textures.resolve(tex0(0x100, gs::kPsmct32, 11, 2), texa) == textures.placeholder());

    return pixels;
}

// Checks the pool's identities: one handle per texture and format, re-converted on a new upload,
// dropped after a while unless it is an asset.
void test_pool() {
    TexturePool textures;

    CHECK(textures.size() == 1);  // the placeholder
    const gs::Texa texa{0, false, 0x80};

    // Nothing there yet: the placeholder.
    CHECK(textures.resolve(tex0(0x100, gs::kPsmct32, 2, 2), texa) == textures.placeholder());

    const std::vector<std::uint8_t> pixels = check_pool_direct(textures, texa);

    check_pool_indexed(textures, texa);

    // A texture converted ahead and placed at a base pointer wins over
    // TEX0's format; a later upload there replaces it.
    Rgba8Image asset(2, 2);

    asset.set_texel(0, 0, rgba(1, 2, 3, 4));
    const TextureHandle f = textures.add(asset, AlphaScale::Full, "asset");

    textures.place(0x500, f);
    CHECK(textures.resolve(tex0(0x500, gs::kPsmt4, 4, 4), texa) == f);
    CHECK(textures.alpha_scale(f) == AlphaScale::Full);
    CHECK(textures.name(f) == "asset");
    textures.upload(upload(0x500, gs::kPsmct32, 4, 4, pixels));
    CHECK(textures.resolve(tex0(0x500, gs::kPsmct32, 2, 2), texa) != f);

    // A chain is asked for by a draw that tiles the picture (an effect strip with a mipmapped
    // TEX1); a texture made without one gets it, and the others never do.
    CHECK(!textures.has_mipmaps(f));
    CHECK(textures.ensure_mipmaps(f) && textures.has_mipmaps(f));
    CHECK(textures.ensure_mipmaps(f));
    CHECK(!textures.ensure_mipmaps(0) && !textures.ensure_mipmaps(0x7FFFFFF));
    CHECK(!gs::Tex1::decode(0x60).mipmapped());                      // bilinear, one level
    CHECK(!gs::Tex1::decode(5u << 6).mipmapped());                   // MXL 0
    CHECK(gs::Tex1::decode(0x20u | 5u << 6 | 6u << 2).mipmapped());  // linear mipmap linear, MXL 6
    CHECK(gs::Tex1::decode(2u << 6 | 1u << 2).mipmapped());

    // Conversions nobody uses are dropped after a while; assets stay.
    const std::size_t before = textures.size();

    // Enough frames for an unused conversion to be dropped.
    for (std::uint32_t i = 0; i <= TexturePool::kKeepFrames; ++i) {
        textures.end_frame();
    }

    CHECK(textures.size() < before);
    CHECK(textures.image(f).width == 2);
    CHECK(textures.image(textures.placeholder()).width == 8);
}

// Returns a 256 x 128 glyph page, clear but for a 6 x 12 glyph at (`glyph_x`, `glyph_y`).
std::vector<std::uint8_t> glyph_page(int glyph_x, int glyph_y) {
    std::vector<std::uint8_t> pixels(std::size_t{256} * 128 * 4);

    // A 6 x 12 glyph at (glyph_x, glyph_y).
    for (int y = glyph_y; y < glyph_y + 12; ++y) {
        // Each texel of the row.
        for (int x = glyph_x; x < glyph_x + 6; ++x) {
            pixels[(static_cast<std::size_t>(y) * 256 + x) * 4 + 3] = 0x80;
        }
    }

    return pixels;
}

// A glyph page's distance field belongs to its contents. A conversion nobody used for a while is
// dropped and its handle given to the next one; a field remembered by that handle (and a sample of
// its texels, which a sparse page leaves mostly empty) was drawn for another page: the HUD's
// digits with a page of letters, or with nothing.
void test_glyph_fields() {
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};

    gs::Tex0 t = tex0(0x600, gs::kPsmct32, 8, 7);

    t.tbw = 4;
    textures.upload(upload(0x600, gs::kPsmct32, 256, 128, glyph_page(10, 10)));
    const TextureHandle digits = textures.resolve(t, texa);
    const TextureHandle digits_field = textures.distance_field(digits);

    CHECK(digits_field != digits);

    // Enough frames for the unused page to be dropped while its field is kept. The field is drawn
    // (and kept) while the page itself goes unused, so that the page's handle is the one given
    // again.
    for (std::uint32_t i = 0; i < TexturePool::kKeepFrames; ++i) {
        CHECK(textures.distance_field(digits) == digits_field);
        textures.end_frame();
    }

    textures.end_frame();

    textures.upload(upload(0x600, gs::kPsmct32, 256, 128, glyph_page(40, 60)));
    const TextureHandle letters = textures.resolve(t, texa);

    CHECK(letters == digits);  // the handle given again, as the pool does
    const TextureHandle letters_field = textures.distance_field(letters);

    CHECK(letters_field != digits_field);
    CHECK(
        textures.image(letters_field).texel(43 * 4, 66 * 4) >> 24 > 0x80
    );  // inside the new glyph
}

// Text that comes back after a pause (a counter shown again): its field was dropped with the
// texture, and making it again was a hitch of its own. The field's texels rest a while, so it comes
// back the same without being made again; the oldest rest goes once kRestingFields have.
void test_resting_fields() {
    TexturePool textures;

    auto font = [&textures](int glyph_x) {
        Rgba8Image image(16, 8);
        image.set_texel(glyph_x, 3, rgba(0x80, 0x80, 0x80, 0x80));
        return textures.add(image, AlphaScale::Gs, std::format("font {}", glyph_x));
    };
    auto drop_all = [&textures] {
        // Enough frames for every unused field to be dropped.
        for (std::uint32_t i = 0; i <= TexturePool::kKeepFrames; ++i) {
            textures.end_frame();
        }
    };
    const TextureHandle first = font(2);
    const Rgba8Image made = textures.image(textures.distance_field(first));

    CHECK(textures.fields_made() == 1);
    drop_all();

    const TextureHandle again = textures.distance_field(first);

    CHECK(textures.fields_made() == 1);  // taken from the rest, not made again
    CHECK(textures.image(again).pixels == made.pixels);
    CHECK(textures.name(again) == "font 2 (distance field)");

    // More pages than rest: the first one's field is made again.
    drop_all();

    // One more page than the pool keeps fields at rest for.
    for (int x = 4; x < 4 + static_cast<int>(TexturePool::kRestingFields); ++x) {
        textures.distance_field(font(x));
        drop_all();
    }

    const std::size_t before = textures.fields_made();

    CHECK(textures.image(textures.distance_field(first)).pixels == made.pixels);
    CHECK(textures.fields_made() == before + 1);
}

// Sizes no texture the chip samples can have: an empty image, not an allocation. A garbage TEX0
// (an unknown format, 32768 x 16384 texels) reaching convert() would make its blank image's
// w * h * 4 in int -2^31, which operator new would be asked for as 2^64 - 2^31 bytes.
void test_absurd_sizes() {
    const std::vector<std::uint8_t> none;

    // Every format, and one the chip does not have.
    for (const int psm_value :
         {int{gs::kPsmct32}, int{gs::kPsmct16}, int{gs::kPsmt8}, int{gs::kPsmt4}, 0x3F}) {
        const auto psm = static_cast<std::uint8_t>(psm_value);
        const Rgba8Image huge = convert(none, psm, 32768, 16384, {}, kTexa, AlphaScale::Gs);

        CHECK(huge.width == 0 && huge.height == 0 && huge.pixels.empty());
        CHECK(convert(none, psm, 1025, 4, {}, kTexa, AlphaScale::Gs).pixels.empty());
        CHECK(convert(none, psm, 4, 0, {}, kTexa, AlphaScale::Gs).pixels.empty());
        CHECK(convert(none, psm, -8, 4, {}, kTexa, AlphaScale::Gs).pixels.empty());
        // The chip's largest is still converted.
        CHECK(
            convert(none, psm, 1024, 1024, {}, kTexa, AlphaScale::Gs).pixels.size()
            == std::size_t{1024} * 1024u * 4u
        );
    }

    const Rgba8Image negative(-1, 5);

    CHECK(negative.width == 0 && negative.pixels.empty());

    // The pool, asked for such a texture in a format it does not know (the crash's case), draws
    // the placeholder.
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};

    textures.upload(upload(0x100, gs::kPsmct32, 4, 4, std::vector<std::uint8_t>(64, 1)));
    CHECK(textures.resolve(tex0(0x100, 0x3F, 15, 14), texa) == textures.placeholder());
    CHECK(textures.resolve(tex0(0x100, 0x3F, 14, 15), texa) == textures.placeholder());
    CHECK(textures.size() == 1);
}

// Sets the alpha of a glyph's 2 x 5 stroke inside its 4 x 8 cell at (`gx`, `gy`) of a 32-texel
// wide page.
void draw_number_glyph(std::vector<std::uint8_t>& pixels, int gx, int gy) {
    // The glyph's 2 x 5 stroke inside its 4 x 8 cell.
    for (int y = gy + 1; y < gy + 6; ++y) {
        // Each texel of the row.
        for (int x = gx + 1; x < gx + 3; ++x) {
            pixels[(static_cast<std::size_t>(y) * 32 + x) * 4 + 3] = 0x80;
        }
    }
}

// A 32 x 16 page whose glyphs spell the frame's number in binary: a new content every frame.
std::vector<std::uint8_t> number_page(std::uint32_t n) {
    std::vector<std::uint8_t> pixels(std::size_t{32} * 16 * 4);

    // Each of the 16 bits draws a glyph when it is set.
    for (int bit = 0; bit < 16; ++bit) {
        // A clear bit draws nothing.
        if ((n >> bit & 1u) == 0) {
            continue;
        }

        draw_number_glyph(pixels, (bit % 8) * 4, (bit / 8) * 8);
    }

    return pixels;
}

// A long session's worth of frames: text whose glyph page changes (the bolt counter, a timer) is
// drawn as a distance field, and an animated texture's palette cycles. What the pool holds must
// stay bounded by what the last kKeepFrames frames used. Distance fields were kept for good: every
// content a glyph page ever had kept a field four times its size until the game was closed.
void test_long_session() {
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};

    const gs::Tex0 glyphs = tex0(0x600, gs::kPsmct32, 5, 4);

    // An 8-bit texture at 0x680 with its CLUT at 0x6C0, the CLUT sent again each frame with
    // another colour.
    textures.upload(upload(0x680, gs::kPsmt8, 16, 16, std::vector<std::uint8_t>(256, 7)));
    const gs::Tex0 animated = tex0(0x680, gs::kPsmt8, 4, 4, 0x6C0);
    // An asset whose field is drawn for a while, then not.
    Rgba8Image font(8, 8);

    font.set_texel(3, 3, rgba(0x80, 0x80, 0x80, 0x80));
    const TextureHandle asset = textures.add(font, AlphaScale::Gs, "font");
    const TextureHandle asset_field = textures.distance_field(asset);

    CHECK(asset_field != asset);

    constexpr std::uint32_t kFrames = 2000;  // about 33 seconds at 60 a second
    std::size_t most = 0;

    // Two thousand frames, each with new glyphs.
    for (std::uint32_t frame = 1; frame <= kFrames; ++frame) {
        textures.upload(upload(0x600, gs::kPsmct32, 32, 16, number_page(frame)));
        const TextureHandle text = textures.resolve(glyphs, texa);
        const TextureHandle field = textures.distance_field(text);

        CHECK(field != text && textures.image(field).width == 128);
        std::vector<std::uint8_t> clut = clut256();

        clut[std::size_t{7} * 4] = static_cast<std::uint8_t>(frame);
        textures.upload(upload(0x6C0, gs::kPsmct32, 16, 16, clut));
        const TextureHandle anim = textures.resolve(animated, texa);

        CHECK(textures.image(anim).texel(0, 0) == rgba(frame & 0xFFu, 255 - 7, 7, 0x80));
        textures.end_frame();
        most = std::max(most, textures.size());
    }

    // Per frame at most a page, its field and the animated texture, each kept kKeepFrames frames,
    // and the placeholder and the asset.
    CHECK(most <= 3 * (TexturePool::kKeepFrames + 1) + 2);
    CHECK(textures.size() <= 3 * (TexturePool::kKeepFrames + 1) + 2);

    // The asset's field went with the rest, and its handle may be another texture now: asked for
    // again, it is made again, at the asset's size times four.
    const TextureHandle again = textures.distance_field(asset);

    CHECK(again != asset);
    CHECK(textures.image(again).width == 32 && textures.image(again).height == 32);
    CHECK(textures.name(again) == "font (distance field)");
    // A page drawn again after its field was dropped gets a field of its own contents.
    textures.upload(upload(0x600, gs::kPsmct32, 32, 16, number_page(1)));
    const TextureHandle first = textures.resolve(glyphs, texa);
    const TextureHandle first_field = textures.distance_field(first);

    CHECK(textures.image(first_field).texel(1 * 4 + 2, 3 * 4) >> 24 > 0x80);  // inside glyph 0
    CHECK(textures.image(first_field).texel(5 * 4 + 2, 3 * 4) >> 24 < 0x80);  // glyph 1 is off
}

// Checks a texture that is the second page of a larger upload.
void check_inner_texture(TexturePool& textures, const gs::Texa& texa) {
    // 64 x 64 32-bit pixels at block 0x200, one page wide: the texture at block 0x220 is its second
    // page, lines 32 to 63.
    ImageUpload big{
        0x200, 1, gs::kPsmct32, 0, 0, 64, 64, std::vector<std::uint8_t>(std::size_t{64} * 64 * 4)
    };

    // Each line's red is its number, so the second page starts at red 32.
    for (int y = 0; y < 64; ++y) {
        // Each pixel of the line.
        for (int x = 0; x < 64; ++x) {
            big.data[(static_cast<std::size_t>(y) * 64 + x) * 4] = static_cast<std::uint8_t>(y);
            big.data[(static_cast<std::size_t>(y) * 64 + x) * 4 + 3] = 0x80;
        }
    }

    textures.upload(big);
    const TextureHandle inner = textures.resolve(tex0(0x220, gs::kPsmct32, 6, 5), texa);

    CHECK(inner != textures.placeholder());

    // The texels are only there when the texture was found.
    if (inner != textures.placeholder()) {
        CHECK(textures.image(inner).texel(0, 0) == rgba(32, 0, 0, 0x80));
        CHECK(textures.image(inner).texel(5, 31) == rgba(63, 0, 0, 0x80));
    }
}

// Checks that a texture keeps the CLUT TEX0 loaded after another is sent to its place.
void check_loaded_clut(TexturePool& textures, const gs::Texa& texa) {
    // An 8-bit texture whose 256-colour CLUT is at block 0x300; TEX0 loads it, then the game puts
    // another CLUT there: the texture keeps the loaded colours.
    const ImageUpload indices{0x280, 2, gs::kPsmt8, 0, 0, 2, 1, {1, 2}};

    textures.upload(indices);
    auto clut = [](std::uint8_t red) {
        ImageUpload c{
            0x300,
            1,
            gs::kPsmct32,
            0,
            0,
            16,
            16,
            std::vector<std::uint8_t>(std::size_t{16} * 16 * 4)
        };

        // All 256 entries of one red.
        for (std::size_t i = 0; i < 256; ++i) {
            c.data[i * 4] = red;
            c.data[i * 4 + 3] = 0x80;
        }

        return c;
    };
    gs::Tex0 t8 = tex0(0x280, gs::kPsmt8, 1, 0, 0x300);

    t8.tbw = 2;
    textures.upload(clut(10));
    textures.load_clut(t8);
    textures.upload(clut(99));
    const TextureHandle loaded = textures.resolve(t8, texa);

    CHECK(textures.image(loaded).texel(0, 0) == rgba(10, 0, 0, 0x80));
    textures.load_clut(t8);  // loaded again: the new one
    CHECK(textures.image(textures.resolve(t8, texa)).texel(0, 0) == rgba(99, 0, 0, 0x80));
}

// What the 2D layer needs of the pool beyond whole textures at their own base: a texture or CLUT
// inside a larger transfer, and a CLUT read as it was when TEX0 loaded it.
void test_inside_and_loaded() {
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};

    check_inner_texture(textures, texa);

    check_loaded_clut(textures, texa);

    // A 16-colour CLUT sent inside a larger transfer: block 0x341 is the second block of the
    // upload at 0x340, pixels 8 to 15 of its first two rows.
    ImageUpload sheet{
        0x340, 1, gs::kPsmct32, 0, 0, 64, 32, std::vector<std::uint8_t>(std::size_t{64} * 32 * 4)
    };

    // Each pixel's green is its column, so the CLUT's entries read 8 to 15.
    for (int y = 0; y < 32; ++y) {
        // Each pixel of the row.
        for (int x = 0; x < 64; ++x) {
            sheet.data[(static_cast<std::size_t>(y) * 64 + x) * 4 + 1] =
                static_cast<std::uint8_t>(x);
            sheet.data[(static_cast<std::size_t>(y) * 64 + x) * 4 + 3] = 0x80;
        }
    }

    textures.upload(sheet);
    textures.upload(ImageUpload{0x380, 1, gs::kPsmt4, 0, 0, 2, 1, {0x10}});
    const TextureHandle four = textures.resolve(tex0(0x380, gs::kPsmt4, 1, 0, 0x341), texa);

    CHECK(textures.image(four).texel(0, 0) == rgba(0, 8, 0, 0x80));
    CHECK(textures.image(four).texel(1, 0) == rgba(0, 9, 0, 0x80));
}

// A pool that converts every upload and one that caches them, to compare.
struct CachePair {
    // The pool that converts every upload.
    TexturePool reference;
    // The pool that reuses uploads it has seen.
    TexturePool cached;
    // The texture compared after every upload.
    gs::Tex0 sample = tex0(0x342, gs::kPsmct32, 3, 3);
};

// The TEXA the cache checks read.
constexpr gs::Texa kCacheTexa{0, false, 0x80};

// Checks that both pools convert `texture` the same.
void compare_pools(CachePair& pools, const gs::Tex0& texture) {
    const auto a = pools.reference.resolve(texture, kCacheTexa);
    const auto b = pools.cached.resolve(texture, kCacheTexa);

    CHECK(pools.reference.image(a).pixels == pools.cached.image(b).pixels);
}

// Sends `image` to both pools, checks that the cached one reused it when `reused`, and compares
// the sample.
void send_both(CachePair& pools, const ImageUpload& image, bool reused) {
    pools.reference.upload(image);
    CHECK(pools.cached.upload_cached(image) == reused);
    compare_pools(pools, pools.sample);
}

// Repeated transfers still replace an asset placed at the exact base of `a`.
void check_cached_placed(CachePair& pools, const ImageUpload& a) {
    const gs::Texa texa = kCacheTexa;

    // Repeated transfers still replace an asset placed at the exact base.
    const Rgba8Image red(8, 8);
    const auto pa = pools.reference.add(red, AlphaScale::Gs, "placed");
    const auto pb = pools.cached.add(red, AlphaScale::Gs, "placed");

    pools.reference.place(a.dbp, pa);
    pools.cached.place(a.dbp, pb);
    send_both(pools, a, true);
    compare_pools(pools, tex0(a.dbp, gs::kPsmct32, 3, 3));
    CHECK(pools.cached.resolve(tex0(a.dbp, gs::kPsmct32, 3, 3), texa) != pb);
}

// Loaded CLUTs stay loaded until explicitly refreshed; animated palette
// changes and identical reuploads must behave like the uncached path.
void check_cached_cluts(CachePair& pools) {
    // Loaded CLUTs stay loaded until explicitly refreshed; animated palette
    // changes and identical reuploads must behave like the uncached path.
    const auto indices = upload(0x280, gs::kPsmt8, 16, 16, std::vector<std::uint8_t>(256, 7));
    auto palette = upload(0x300, gs::kPsmct32, 16, 16, clut256());
    const auto indexed = tex0(0x280, gs::kPsmt8, 4, 4, 0x300);

    send_both(pools, indices, false);
    send_both(pools, palette, false);
    pools.reference.load_clut(indexed);
    pools.cached.load_clut(indexed);
    send_both(pools, indices, true);
    send_both(pools, palette, true);
    compare_pools(pools, indexed);
    palette.data[std::size_t{7} * 4] ^= 0xff;
    send_both(pools, palette, false);
    compare_pools(pools, indexed);
    pools.reference.load_clut(indexed);
    pools.cached.load_clut(indexed);
    compare_pools(pools, indexed);
    send_both(pools, palette, true);
    compare_pools(pools, indexed);
}

// Returns `a` with shape or addressing field `field` changed.
ImageUpload changed_shape(const ImageUpload& a, unsigned field) {
    ImageUpload shape = a;

    // The field this round changes.
    switch (field) {
        // The buffer width.
        case 0:
            shape.dbw = 2;
            break;
        // The pixel format.
        case 1:
            shape.dpsm = gs::kPsmct16;
            break;
        // The left edge.
        case 2:
            shape.x = 1;
            break;
        // The top edge.
        case 3:
            shape.y = 1;
            break;
        // The width.
        case 4:
            shape.width = 32;
            break;
        // The height.
        case 5:
            shape.height = 16;
            break;
        // No other field: the loop stops at six.
        default:
            break;
    }

    return shape;
}

// Every shape/addressing field participates in reuse, not just bytes.
void check_cached_shapes(CachePair& pools, const ImageUpload& a) {
    // Six fields, each changed alone.
    for (unsigned field = 0; field < 6; ++field) {
        const ImageUpload shape = changed_shape(a, field);

        send_both(pools, shape, false);
        send_both(pools, shape, true);
        send_both(pools, a, false);
    }
}

// Checks that uploads the pool caches convert the same as uploads converted each time.
void test_cached_uploads() {
    CachePair pools;
    const gs::Texa texa = kCacheTexa;

    // Overlapping transfers must keep their sequence even when bytes match.
    const auto a = upload(0x340, gs::kPsmct32, 64, 32, std::vector<std::uint8_t>(8192, 0x11));
    const auto b = upload(0x341, gs::kPsmct32, 64, 32, std::vector<std::uint8_t>(8192, 0x55));

    send_both(pools, a, false);
    send_both(pools, b, false);
    const auto before = pools.cached.image(pools.cached.resolve(pools.sample, texa)).pixels;

    send_both(pools, a, true);
    CHECK(pools.cached.image(pools.cached.resolve(pools.sample, texa)).pixels != before);
    send_both(pools, b, true);
    send_both(pools, a, true);
    check_cached_placed(pools, a);
    check_cached_cluts(pools);
    check_cached_shapes(pools, a);
}

// Writes a marker instead of PNG bytes so dump tests need no image library.
bool save_dump_marker(const std::filesystem::path& file, const Rgba8Image&) {
    return std::ofstream(file).put('x').good();
}

// Checks a draw's export after an invisible draw of identical pixels populated the conversion
// cache.
bool empty_alpha_upload_is_dumped(const gs::Tex0& sample, const gs::Alpha* blend) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openrac_empty_alpha_dump_test";
    std::error_code error;

    fs::remove_all(root, error);
    CHECK(!error);
    texture_pack::configure({}, root, {.save = save_dump_marker});
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};
    // The synthetic 2x2 image at block 0x100 carries red RGB beneath zero alpha.
    std::vector<std::uint8_t> pixels(std::size_t{2} * 2 * 4);

    pixels[0] = 255;
    textures.upload(upload(0x100, gs::kPsmct32, 2, 2, pixels));
    const gs::Tex0 invisible = tex0(0x100, gs::kPsmct32, 1, 1);
    const gs::Alpha source_over{0, 1, 0, 1, 0};
    const TextureHandle rgba = textures.resolve(invisible, texa, &source_over);

    const fs::path saved =
        root / "Interface"
        / texture_pack::file_name(texture_pack::image_hash(textures.image(rgba)));
    CHECK(!fs::exists(saved));
    const TextureHandle shown = textures.resolve(sample, texa, blend);

    CHECK(textures.image(shown).pixels == textures.image(rgba).pixels);
    const bool dumped = fs::is_regular_file(saved);

    texture_pack::configure({}, {}, {});
    fs::remove_all(root, error);
    CHECK(!error);

    return dumped;
}

// Preserves zero-alpha artwork whenever the sampling or blend can display its colours.
void test_empty_alpha_draw_modes() {
    gs::Tex0 sample = tex0(0x100, gs::kPsmct32, 1, 1);
    const gs::Alpha source_over{0, 1, 0, 1, 0};
    // FIX blending keeps source colour independently of texture alpha; 0x80 is unit weight.
    const gs::Alpha fixed{0, 1, 2, 1, 0x80};
    const gs::Alpha destination{0, 1, 1, 1, 0};

    CHECK(!empty_alpha_upload_is_dumped(sample, &source_over));
    CHECK(empty_alpha_upload_is_dumped(sample, nullptr));
    CHECK(empty_alpha_upload_is_dumped(sample, &fixed));
    CHECK(empty_alpha_upload_is_dumped(sample, &destination));
    sample.tfx = gs::Tfx::Highlight;
    CHECK(empty_alpha_upload_is_dumped(sample, &source_over));
    sample.tfx = gs::Tfx::Decal;
    CHECK(!empty_alpha_upload_is_dumped(sample, &source_over));
    sample.tfx = gs::Tfx::Highlight2;
    CHECK(!empty_alpha_upload_is_dumped(sample, &source_over));
    sample.tcc = false;
    CHECK(empty_alpha_upload_is_dumped(sample, &source_over));
}

// Keeps a settled empty-alpha live upload filtered, while allowing a later visible draw to export
// it.
void test_settled_empty_alpha_upload() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openrac_settled_empty_alpha_dump_test";
    std::error_code error;

    fs::remove_all(root, error);
    CHECK(!error);
    texture_pack::configure({}, root, {.save = save_dump_marker});
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};
    const gs::Tex0 sample = tex0(0x100, gs::kPsmct32, 1, 1);
    const gs::Alpha source_over{0, 1, 0, 1, 0};
    // Distinct 2x2 pictures fill LiveWatch's detection window, with red changing once per tick.
    std::vector<std::uint8_t> pixels(std::size_t{2} * 2 * 4);
    TextureHandle shown = textures.placeholder();

    // The final frame is held by LiveWatch, then sampled again after its settling delay.
    for (std::uint64_t tick = 0; tick < texture_pack::LiveWatch::kLiveTicks; ++tick) {
        textures.set_tick(tick);
        pixels[0] = static_cast<std::uint8_t>(tick);
        textures.upload(upload(sample.tbp0, gs::kPsmct32, 2, 2, pixels));
        shown = textures.resolve(sample, texa, &source_over);
    }

    textures.set_tick(texture_pack::LiveWatch::kLiveTicks + texture_pack::LiveWatch::kMaxGap);
    CHECK(textures.resolve(sample, texa, &source_over) == shown);
    const fs::path saved =
        root / "Interface"
        / texture_pack::file_name(texture_pack::image_hash(textures.image(shown)));
    CHECK(!fs::exists(saved));
    CHECK(textures.resolve(sample, texa) != textures.placeholder());
    CHECK(fs::is_regular_file(saved));
    texture_pack::configure({}, {}, {});
    fs::remove_all(root, error);
    CHECK(!error);
}

// The RAM a particle pass reads, and how often its textures were decoded.
struct ParticleRam {
    // The RAM, 8 KiB.
    std::vector<std::uint8_t> memory = std::vector<std::uint8_t>(8192, 0);
    // How many decodes ran.
    unsigned calls = 0;

    // Decodes the texture of `pixels` with `palette`: a hash of both, or 0 for an address with
    // nothing to decode.
    std::uint32_t decode(std::uint32_t pixels, std::uint32_t palette) {
        ++calls;

        // Null and out-of-range addresses have nothing to decode.
        if (!pixels || !palette || pixels + 1024 > memory.size()
            || palette + 1024 > memory.size()) {
            return 0u;
        }

        return std::uint32_t(
            hash_bytes(memory.data() + pixels, 1024) ^ hash_bytes(memory.data() + palette, 1024)
        );
    }
};

// The pixel and palette addresses each pass resolves, in order.
constexpr std::pair<std::uint32_t, std::uint32_t> kParticlePairs[] =
    {{1024, 2048}, {1024, 3072}, {2048, 3072}, {1024, 2048}, {0, 2048}, {0, 2048}, {8000, 2048}};

// Runs pass `pass` over `ram` with a new cache and checks it; returns the first pair's result,
// which must differ from the last pass's `previous` after the first.
std::uint32_t run_particle_pass(ParticleRam& ram, unsigned pass, std::uint32_t previous) {
    const auto decode = [&](std::uint32_t pixels, std::uint32_t palette) {
        return ram.decode(pixels, palette);
    };
    openrac::game::ParticleTextureCache cache;
    const unsigned before = ram.calls;
    std::vector<std::uint32_t> actual;

    // Each pair of the pass, in order.
    for (const auto& [pixels, palette] : kParticlePairs) {
        actual.push_back(cache.resolve(pixels, palette, decode));
    }

    CHECK(ram.calls - before == 5);

    // A cached pair gives what decoding it again gives.
    for (std::size_t i = 0; i < actual.size(); ++i) {
        CHECK(actual[i] == decode(kParticlePairs[i].first, kParticlePairs[i].second));
    }

    // After the first pass RAM has changed, so the first pair's result is new.
    if (pass) {
        CHECK(actual[0] != previous);
    }

    return actual[0];
}

// Checks that the particle pass's cache decodes each pair once a pass, and anew after RAM changes.
void test_particle_pass_cache() {
    // A pass sees immutable RAM. Equal pixels with different palettes and
    // equal palettes with different pixels must resolve independently.
    ParticleRam ram;

    ram.memory[1024] = 7;
    ram.memory[2048] = 11;
    ram.memory[3072] = 19;
    std::uint32_t previous = 0;

    // Three passes, with RAM changed between them.
    for (unsigned pass = 0; pass < 3; ++pass) {
        previous = run_particle_pass(ram, pass, previous);
        // Animated CLUT on pass two; pixels/address reuse on pass three.
        ram.memory[pass == 0 ? 2048 : 1024] ^= 0x55;
    }
}

// A font's thinnest marks (a one-texel dot, an accent, the TM sign) stay inside the glyph's shape:
// the field's smooth filter passes through the texels instead of blurring them away.
void test_thin_glyph_marks() {
    TexturePool textures;
    Rgba8Image font(16, 16);

    font.set_texel(3, 3, rgba(0x80, 0x80, 0x80, 0x80));  // a dot

    // A vertical stroke one texel wide.
    for (int y = 6; y < 14; ++y) {
        font.set_texel(10, y, rgba(0x80, 0x80, 0x80, 0x80));  // a one-texel stroke
    }

    const TextureHandle glyphs = textures.add(font, AlphaScale::Gs, "font");
    const Rgba8Image& field = textures.image(textures.distance_field(glyphs));

    auto inside = [&field](int x, int y) {
        return (field.texel(x * 4 + 2, y * 4 + 2) >> 24) > 0x80;  // a source texel's centre
    };
    CHECK(inside(3, 3));
    CHECK(inside(10, 9));
    CHECK(!inside(1, 3) && !inside(5, 3) && !inside(8, 9) && !inside(12, 9));
}

// A movie's picture (set_picture): one texture at its block, refilled in place each frame, kept
// while it is shown and read only by a draw that samples it whole.
void test_pictures() {
    TexturePool textures;
    const gs::Texa texa{0, false, 0x80};
    std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4, 7);

    // What the game uploaded there before is not what the memory holds once a picture is put.
    textures.upload(upload(0x700, gs::kPsmct32, 4, 4, std::vector<std::uint8_t>(64, 1)));
    textures.set_picture(0x700, 1, 4, 4, pixels);
    CHECK(textures.picture_at(0x700));
    const TextureHandle first = textures.resolve(tex0(0x700, gs::kPsmct32, 2, 2), texa);

    CHECK(first != textures.placeholder());
    CHECK(textures.image(first).texel(0, 0) == rgba(7, 7, 7, 7));
    CHECK(textures.alpha_scale(first) == AlphaScale::Gs);

    // The next frame: the same texture with the new texels, and no texture more.
    const std::size_t count = textures.size();

    pixels[0] = 200;
    textures.set_picture(0x700, 1, 4, 4, pixels);
    CHECK(textures.resolve(tex0(0x700, gs::kPsmct32, 2, 2), texa) == first);
    CHECK(textures.image(first).texel(0, 0) == rgba(200, 7, 7, 7));
    CHECK(textures.size() == count);

    // A bigger texture at that block, as wide a buffer, holds the picture in its top left (Going
    // Commando's movie strips read 1024 x 1024 over its 512 x 512 picture): the picture's texture,
    // the draw's coordinates scaled to it.
    CHECK(textures.resolve(tex0(0x700, gs::kPsmct32, 3, 4), texa) == first);
    CHECK(textures.uv_scale(first)[0] == 2.0f && textures.uv_scale(first)[1] == 4.0f);
    CHECK(textures.resolve(tex0(0x700, gs::kPsmct32, 2, 2), texa) == first);
    CHECK(textures.uv_scale(first)[0] == 1.0f && textures.uv_scale(first)[1] == 1.0f);

    // Another view of that memory is not the picture: another format, another buffer width, or
    // less than the picture.
    gs::Tex0 other_width = tex0(0x700, gs::kPsmct32, 3, 3);

    other_width.tbw = 2;
    CHECK(textures.resolve(other_width, texa) == textures.placeholder());
    CHECK(textures.resolve(tex0(0x700, gs::kPsmt8, 2, 2), texa) == textures.placeholder());
    CHECK(textures.resolve(tex0(0x700, gs::kPsmct32, 1, 2), texa) == textures.placeholder());

    // Kept while it is not drawn (a paused movie), unlike a converted upload.
    for (std::uint32_t i = 0; i < TexturePool::kKeepFrames * 2; ++i) {
        textures.end_frame();
    }

    CHECK(textures.resolve(tex0(0x700, gs::kPsmct32, 2, 2), texa) == first);

    // Forgotten when the movie ends: the memory is the game's again.
    textures.forget_picture(0x700);
    CHECK(!textures.picture_at(0x700));
    CHECK(textures.resolve(tex0(0x700, gs::kPsmct32, 2, 2), texa) == textures.placeholder());
}

// A level's textures (add) are freed with remove(): the pool outlives the level.
void test_removed_textures() {
    TexturePool textures;
    const std::size_t before = textures.size();
    const TextureHandle level = textures.add(Rgba8Image(64, 64), AlphaScale::Full, "level", true);

    textures.place(0x20000, level);
    CHECK(textures.size() == before + 1);

    // Its texels and its placement go; a second remove of the same handle does nothing.
    textures.remove(level);
    CHECK(textures.size() == before);
    CHECK(!textures.placed(0x20000));
    textures.remove(level);
    CHECK(textures.size() == before);

    // The next level's texture takes the freed handle, and its texels are its own.
    const TextureHandle next = textures.add(Rgba8Image(2, 2), AlphaScale::Full, "next level");

    CHECK(next == level);
    CHECK(textures.image(next).width == 2);
    textures.remove(0);
    CHECK(textures.size() == before + 1);
}

}  // namespace

// Runs texture conversion, cache and dump regressions without a graphics context.
int main() {
    test_pcsx2_texture_pack();
    test_pcsx2_memory_limit();
    test_pcsx2_dds_blocks();
    test_pcsx2_other_formats();
    test_direct_colour();
    test_palettes();
    test_indexed();
    test_layout();
    test_pool();
    test_glyph_fields();
    test_ui_image_sharp();
    test_resting_fields();
    test_thin_glyph_marks();
    test_absurd_sizes();
    test_long_session();
    test_inside_and_loaded();
    test_cached_uploads();
    test_empty_alpha_draw_modes();
    test_settled_empty_alpha_upload();
    test_particle_pass_cache();
    test_pictures();
    test_removed_textures();

    return openrac::test::result();
}
