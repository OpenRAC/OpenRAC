// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pool's textures of the games' uploads (TexturePool): the images sent to a place, converted with
// their palette when a draw samples them, and replaced by a texture pack's pictures.

#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "polaris/assets/textures/interface_run.h"
#include "polaris/assets/textures/masked_pictures.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/sharp_cells.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/assets/textures/texture_pool_internal.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/gpu/device.h"

namespace openrac::renderer {

namespace {

// A PCSX2 region in one word for a texture's key: left, top, right and bottom, 16 bits each. A side
// a region sets has a right (or bottom) above 0, so 0 is no region.
std::uint64_t region_bits(const pcsx2_pack::Region& region) {
    constexpr int kSide = 16;

    return static_cast<std::uint64_t>(region.left)
           | (static_cast<std::uint64_t>(region.top) << kSide)
           | (static_cast<std::uint64_t>(region.right) << (2 * kSide))
           | (static_cast<std::uint64_t>(region.bottom) << (3 * kSide));
}

// Proves zero texture alpha leaves the destination colour unchanged for this sampling state.
bool empty_alpha_is_invisible(const gs::Tex0& tex0, const Blend* blend) {
    // Highlight adds vertex alpha; RGB-only and unknown or unblended draws can display these
    // colours.
    if (!tex0.tcc || tex0.tfx == gs::Tfx::Highlight || blend == nullptr) {
        return false;
    }

    // Drawn over by the source's alpha: zero alpha removes all texture colour (direct.frag).
    return *blend == Blend::of(BlendMode::Mix);
}

}  // namespace

// Match the page coverage used when resolving an address inside an uploaded rectangle.
std::uint32_t ImageUpload::end_block() const {
    const int bits = std::max(gs::bits_per_pixel(dpsm), 4);

    const std::uint64_t line =
        static_cast<std::uint64_t>(std::max<std::uint32_t>(dbw, 1)) * 64 * bits / 8;
    const std::uint64_t bytes =
        (static_cast<std::uint64_t>(y) + std::max<std::uint32_t>(height, 1)) * line;

    return dbp + static_cast<std::uint32_t>((bytes + 8191) / 8192 * 32);
}

void TexturePool::upload(ImageUpload upload) {
    // The same transfer again (the 2D layer sends its pages every frame): only its order changes,
    // without hashing the bytes again.
    if (repeat_upload(upload)) {
        return;
    }

    Stored stored;

    const std::uint64_t shape[] =
        {upload.width, upload.height, upload.dpsm, upload.dbw, upload.x, upload.y};
    stored.hash = hash_bytes(upload.data.data(), upload.data.size())
                  ^ (hash_bytes(reinterpret_cast<const std::uint8_t*>(shape), sizeof(shape)) << 1);
    stored.sequence = ++m_sequence;
    // The pages the rectangle's last row reaches, in its format's page size (a page is 32 blocks
    // whatever the format: 64 x 32 pixels of 32 bits, 64 x 64 of 16, 128 x 64 of 8, 128 x 128 of
    // 4).
    stored.end = upload.end_block();
    stored.upload = std::move(upload);
    const std::uint32_t dbp = stored.upload.dbp;

    m_uploads[dbp] = std::move(stored);
    // An upload replaces a texture placed at the same base pointer.
    m_placed.erase(dbp);
}

bool TexturePool::upload_cached(const ImageUpload& upload) {
    // The same upload as last time needs no work.
    if (repeat_upload(upload)) {
        return true;
    }

    this->upload(upload);

    return false;
}

const TexturePool::Stored* TexturePool::upload_at(
    std::uint32_t block, std::uint32_t& offset
) const {
    offset = 0;

    // An upload starting at this block is the answer.
    if (auto it = m_uploads.find(block); it != m_uploads.end()) {
        return &it->second;
    }

    const Stored* best = nullptr;

    // Otherwise the latest upload that covers this block.
    for (const auto& [base, stored] : m_uploads) {
        // An upload that starts below the block and ends past it covers it.
        if (base < block && block < stored.end && base < 0x10000u
            && (best == nullptr || stored.sequence > best->sequence)) {
            best = &stored;
        }
    }

    // The block's place inside the covering upload.
    if (best != nullptr) {
        offset = block - best->upload.dbp;
    }

    return best;
}

namespace {

// What a texture and its upload share: the upload's width, the texture's, and the rows and
// columns both hold.
struct Shared {
    int up_w;
    int tw;
    int rows;
    int columns;
};

// The upload's rows copied into `out`, a raster of whole-byte texels `bytes` each.
void copy_rows(
    const ImageUpload& up, std::size_t bytes, const Shared& shared, std::vector<std::uint8_t>& out
) {
    // Copy each row the texture and the upload share.
    for (int y = 0; y < shared.rows; ++y) {
        const std::size_t src =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(shared.up_w) * bytes;
        const std::size_t dst =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(shared.tw) * bytes;
        const std::size_t count = static_cast<std::size_t>(shared.columns) * bytes;

        // A row past the end of the upload's data is left as zeros.
        if (src + count <= up.data.size()) {
            std::copy_n(
                up.data.begin() + static_cast<std::ptrdiff_t>(src),
                count,
                out.begin() + static_cast<std::ptrdiff_t>(dst)
            );
        }
    }
}

// The upload's 4-bit texels copied into `out`, nibble by nibble.
void copy_nibbles(const ImageUpload& up, const Shared& shared, std::vector<std::uint8_t>& out) {
    // 4-bit: nibble by nibble.
    for (int y = 0; y < shared.rows; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < shared.columns; ++x) {
            const auto s = static_cast<std::size_t>(y) * static_cast<std::size_t>(shared.up_w)
                           + static_cast<std::size_t>(x);
            const auto d = static_cast<std::size_t>(y) * static_cast<std::size_t>(shared.tw)
                           + static_cast<std::size_t>(x);

            // A nibble past the end of the upload's data is left as zero.
            if (s / 2 >= up.data.size()) {
                continue;
            }

            const std::uint8_t v = (s & 1) != 0 ? up.data[s / 2] >> 4 : up.data[s / 2] & 0x0F;

            out[d / 2] = static_cast<std::uint8_t>(
                (d & 1) != 0 ? (out[d / 2] & 0x0F) | (v << 4) : (out[d / 2] & 0xF0) | v
            );
        }
    }
}

// The upload's rectangle in its own format `psm`, cropped or padded to `tw` x `th`.
std::vector<std::uint8_t> same_format_raster(
    const ImageUpload& up, std::uint8_t psm, int tw, int th
) {
    std::vector<std::uint8_t> out(image_bytes(psm, tw, th));
    const int raster = raster_bits(psm);

    const int up_w = static_cast<int>(up.width);
    const Shared shared{up_w, tw, std::min(th, static_cast<int>(up.height)), std::min(tw, up_w)};

    // Whole-byte formats are copied a row at a time; 4-bit ones a nibble at a time.
    if (raster % 8 == 0) {
        copy_rows(up, static_cast<std::size_t>(raster / 8), shared, out);
    } else {
        copy_nibbles(up, shared, out);
    }

    return out;
}

}  // namespace

std::vector<std::uint8_t> TexturePool::texture_raster(
    const Stored& stored, const gs::Tex0& tex0, int tw, int th
) const {
    const ImageUpload& up = stored.upload;
    const int up_w = static_cast<int>(up.width);
    const int up_h = static_cast<int>(up.height);

    // A texture not at the start of its upload is read through the chip's layout.
    if (tex0.tbp0 != up.dbp || up.x != 0 || up.y != 0) {
        // Inside a larger transfer, or a transfer into the middle of a buffer: through the chip's
        // layout, from where the rectangle lies to where the texture starts.
        return reinterpret_at(
            up.data,
            up.dpsm,
            static_cast<int>(up.x),
            static_cast<int>(up.y),
            up_w,
            up_h,
            up.dbw,
            tex0.tbp0 - up.dbp,
            tex0.psm,
            tw,
            th,
            std::max<std::uint32_t>(tex0.tbw, 1)
        );
    }

    const bool both_16 = gs::bits_per_pixel(up.dpsm) == 16 && gs::bits_per_pixel(tex0.psm) == 16;

    // A different format, or a texture larger than its upload, is read through the chip's layout.
    if ((up.dpsm != tex0.psm && !both_16) || tw > tex0.width() || th > tex0.height()) {
        // Sent in one format and read in another (an 8-bit texture sent as
        // 32-bit pixels, say): the only case that needs the chip's layout.
        return reinterpret(
            up.data,
            up.dpsm,
            up_w,
            up_h,
            up.dbw,
            tex0.psm,
            tw,
            th,
            std::max<std::uint32_t>(tex0.tbw, 1)
        );
    }

    // Same format: the rectangle, cropped or padded to the texture's size.
    return same_format_raster(up, tex0.psm, tw, th);
}

std::vector<TexturePool::CropBlock> TexturePool::crop_border(
    const gs::Tex0& tex0, std::array<int, 2> extent
) const {
    std::vector<CropBlock> border;

    // PSMT8 is arranged in 16x16 blocks. A crop may include texels written by
    // the next upload, even though the draw's TEX0 still names the atlas.
    for (int y = 0; y < extent[1]; y += 16) {
        const int left = y + 16 <= tex0.height() ? tex0.width() & ~15 : 0;

        // Look up each block the crop extent covers past the texture's own.
        for (int x = left; x < extent[0]; x += 16) {
            const auto address = swizzle::nibble_address(tex0.psm, x, y, tex0.tbp0, tex0.tbw);
            std::uint32_t offset = 0;

            const auto* upload =
                upload_at(static_cast<std::uint32_t>(address / 512) & 0x3FFF, offset);
            border.push_back({x, y, offset, upload});
        }
    }

    return border;
}

bool TexturePool::clut_in_memory(const gs::Tex0& tex0, Clut& out) const {
    const int entries = palette_entries(tex0.psm);
    std::uint32_t offset = 0;
    const Stored* stored = entries == 0 ? nullptr : upload_at(tex0.cbp, offset);

    // No upload holds the CLUT's block, so it is not in memory.
    if (stored == nullptr) {
        return false;
    }

    const ImageUpload& up = stored->upload;

    out.cpsm = tex0.cpsm;
    out.entries = entries;

    // A CLUT that is its own whole upload is used as it was sent.
    if (offset == 0 && up.x == 0 && up.y == 0) {
        out.data = up.data;
        out.cpsm = up.dpsm;
        out.width = std::max<int>(static_cast<int>(up.width), 1);
        out.hash = stored->hash;
        return true;
    }

    // Inside a larger transfer: the CLUT's own rectangle (16 x 16 for 256 entries, 8 x 2 for 16),
    // read out of it through the chip's layout.
    out.width = entries == 256 ? 16 : 8;
    const int height = entries == 256 ? 16 : 2;

    out.data = reinterpret_at(
        up.data,
        up.dpsm,
        static_cast<int>(up.x),
        static_cast<int>(up.y),
        static_cast<int>(up.width),
        static_cast<int>(up.height),
        up.dbw,
        offset,
        tex0.cpsm,
        out.width,
        height,
        1
    );
    out.hash = stored->hash ^ (static_cast<std::uint64_t>(offset) * 0x9E3779B97F4A7C15ull);

    return true;
}

const TexturePool::Clut* TexturePool::palette_clut(const gs::Tex0& tex0, Clut& now) {
    // CSM2 is logged and read as CSM1.
    if (tex0.csm) {
        // CSM2 (a CLUT as one row of a larger image, placed by TEXCLUT) is
        // not used by the games read so far.
        log::debug("CSM2 CLUT at block {:#x} read as CSM1", tex0.cbp);
    }

    // A CLUT found in memory now is used.
    if (clut_in_memory(tex0, now)) {
        return &now;
    }

    static log::Capped told(50);

    // The missing CLUT is logged at most 50 times, and only with verbose logging.
    if (log::verbose_on() && told()) {
        log::verbose(
            "2D: no CLUT at block {:#x} for the texture at {:#x}: drawn transparent",
            tex0.cbp,
            tex0.tbp0
        );
    }

    return nullptr;
}

// One conversion of an upload, as convert_upload() works it out step by step.
struct TexturePool::Conversion {
    Conversion(const gs::Tex0& tex0_in, const gs::Texa& texa_in) : tex0(tex0_in), texa(texa_in) {}

    const gs::Tex0& tex0;
    const gs::Texa& texa;
    const Stored* stored = nullptr;
    std::uint32_t offset = 0;  // how far into the upload the texture starts, in blocks
    int entries = 0;           // its palette's entries; 0 for a colour texture
    bool indexed = false;
    Clut now;  // the CLUT read from memory, when none was loaded
    const Clut* clut = nullptr;
    std::vector<std::uint32_t> colours;
    // The extent PCSX2 crops reach, the blocks past the texture they read, and those by hash.
    std::array<int, 2> extent{};
    std::vector<CropBlock> border;
    std::uint64_t border_hash = 0;
    pcsx2_pack::Region region;
    Key key{};
    std::vector<std::uint8_t> raster;
    Rgba8Image image;

    // What the packs made of it.
    texture_pack::Replacement replaced;
    bool packed = false;
    bool cropped = false;
    bool pcsx2 = false;
    // A PCSX2 picture still being read in the background: the original is drawn until it is ready.
    bool pending = false;
    std::array<float, 2> uv_scale{1.0f, 1.0f};
    bool dump = false;
    std::vector<std::uint64_t> taken_back;  // the place's earlier dumps, taken back
    // The original, for a dump later (Entry::held): a texture pack of PCSX2's may change `image`.
    std::shared_ptr<const Rgba8Image> held;
    // A texture a built-in painted (the key prompts) is the game's own to a pack and its dump.
    std::vector<sharp_cells::Found> painted;
    Rgba8Image game;
    // A PCSX2 picture of the whole texture is drawn as it is, shared with the pack's cache; the
    // image keeps the game's texels.
    pcsx2_pack::Picture drawn;
    std::uint64_t noted = 0;  // its interface run note
};

void TexturePool::find_crop_reach(Conversion& c) const {
    // An 8-bit texture with a CLUT may have PCSX2 crops that reach past its own size.
    if (c.clut == nullptr || !pcsx2_pack::may_have_crops(c.tex0)) {
        return;
    }

    c.colours = clut_csm1(c.clut->data, c.clut->cpsm, c.clut->width, c.entries, c.texa);
    c.extent = pcsx2_pack::crop_extent(c.tex0, c.colours);

    // Crops past the texture read the blocks around it, which go into the key.
    if (c.extent[0] > c.tex0.width() || c.extent[1] > c.tex0.height()) {
        c.border = crop_border(c.tex0, c.extent);

        // Mix each border block's upload and place into one hash (the FNV-1a prime).
        for (const auto& block : c.border) {
            const std::uint64_t value =
                block.upload ? block.upload->hash ^ (std::uint64_t{block.offset} << 32) : 0;
            c.border_hash = (c.border_hash ^ value) * 1099511628211ull;
        }
    }
}

TexturePool::Key TexturePool::key_of(const Conversion& c, const Blend* dump_blend) {
    const gs::Tex0& tex0 = c.tex0;

    return {
        tex0.tbp0,
        tex0.tbw,
        tex0.tw,
        tex0.th,
        c.indexed ? tex0.cbp : 0,
        tex0.psm,
        c.indexed ? tex0.cpsm : std::uint8_t{0},
        c.texa,
        c.stored->hash ^ (static_cast<std::uint64_t>(c.offset) << 40),
        c.clut != nullptr ? c.clut->hash : 0,
        c.border_hash,
        region_bits(c.region),
        empty_alpha_is_invisible(tex0, dump_blend) && texture_pack::dumping()
    };
}

TextureHandle TexturePool::converted_already(const Key& key) {
    const auto found = m_converted.find(key);

    // No texture converted for the same key yet.
    if (found == m_converted.end()) {
        return 0;
    }

    // A held texture still drawn after the place went quiet is a still picture: dumped now.
    Entry& e = m_entries[found->second - 1];

    // A held texture past LiveWatch::kMaxGap ticks since it was last seen is dumped now.
    if (e.held != nullptr
        && (m_tick < e.held_tick || m_tick - e.held_tick > texture_pack::LiveWatch::kMaxGap)) {
        texture_pack::dump_picture(
            *e.held, {.interface = true, .skip_empty_alpha = key.skip_empty_alpha}
        );
        e.held = nullptr;
    }

    return found->second;
}

namespace {

// OPENRAC_DUMP_TEXTURE=BLOCK (hex): each conversion of a texture at that block is written as a PPM
// (RGB) and its alpha as a PGM, for checking uploads and palettes.
void dump_texture_files(const Rgba8Image& image, const gs::Tex0& tex0) {
    // Unset, it names no block, which is never negative.
    constexpr std::int64_t kNoBlock = -1;

    // Only a texture at the block the variable names is written.
    if (env::integer(env::Var::DumpTexture, kNoBlock) != tex0.tbp0) {
        return;
    }

    static int n = 0;
    const std::string base = std::format("texture_{:04x}_{}", tex0.tbp0, n++);
    std::ofstream rgb(base + ".ppm", std::ios::binary);
    std::ofstream a(base + ".pgm", std::ios::binary);

    // Both files must open before anything is written.
    if (!rgb || !a) {
        return;
    }

    rgb << "P6 " << image.width << ' ' << image.height << " 255\n";
    a << "P5 " << image.width << ' ' << image.height << " 255\n";

    // Write the colour and the alpha of every texel, row by row.
    for (int y = 0; y < image.height; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < image.width; ++x) {
            const std::uint32_t t = image.texel(x, y);

            rgb.put(static_cast<char>(t & 0xFF));
            rgb.put(static_cast<char>((t >> 8) & 0xFF));
            rgb.put(static_cast<char>((t >> 16) & 0xFF));
            a.put(static_cast<char>(t >> 24));
        }
    }

    log::info(
        "texture {:#x} ({}x{}, psm {:#x}, clut {:#x} cpsm {:#x}) written to {}",
        tex0.tbp0,
        image.width,
        image.height,
        tex0.psm,
        tex0.cbp,
        tex0.cpsm,
        base
    );
}

// The texels of the 16 x 16 block at `corner` (`pixels`, raster order) put into `extended`, a
// raster over `extent`: only those inside the extent and outside the texture's own `own` size.
void put_border_block(
    const std::vector<std::uint8_t>& pixels,
    std::array<int, 2> corner,
    std::array<int, 2> extent,
    std::array<int, 2> own,
    std::vector<std::uint8_t>& extended
) {
    const auto [bx, by] = corner;

    // Walk the rows of the 16 x 16 block inside the extent.
    for (int y = by; y < std::min(by + 16, extent[1]); ++y) {
        // Walk the texels of this row.
        for (int x = bx; x < std::min(bx + 16, extent[0]); ++x) {
            // Only texels outside the texture's own rectangle are taken from the block.
            if (x >= own[0] || y >= own[1]) {
                extended
                    [static_cast<std::size_t>(y) * static_cast<std::size_t>(extent[0])
                     + static_cast<std::size_t>(x)] = pixels
                        [static_cast<std::size_t>(y - by) * 16 + static_cast<std::size_t>(x - bx)];
            }
        }
    }
}

// Whether `tex0` claims more texels than the chip samples, up to 1024 x 1024 (TW and TH up to 10);
// a larger claim only arrives in a garbage register write, and converting one would allocate up
// to gigabytes (a 32768 x 32768 RGBA8 image).
bool claims_too_much(const gs::Tex0& tex0) {
    // Within the chip's sizes.
    if (tex0.tw <= 10 && tex0.th <= 10) {
        return false;
    }

    log::debug(
        "texture at block {:#x} claims {} x {} texels; not converted",
        tex0.tbp0,
        tex0.width(),
        tex0.height()
    );

    return true;
}

}  // namespace

std::uint64_t TexturePool::note_conversion(const Conversion& c) const {
    // In an interface run, a texture made from the game's uploads is noted with what it came from.
    if (!m_noting || !interface_run::recording()) {
        return 0;
    }

    std::vector<interface_run::PoolUpload> used{{&c.stored->upload, c.stored->sequence}};

    // The border blocks' uploads are part of what the texture was made from.
    for (const auto& block : c.border) {
        // A border block with no upload adds nothing.
        if (block.upload != nullptr) {
            used.push_back({&block.upload->upload, block.upload->sequence});
        }
    }

    std::optional<ImageUpload> clut_upload;

    // The CLUT is noted too, when there is one.
    if (c.clut != nullptr && c.clut->width > 0) {
        // The CLUT as the conversion read it, as an upload of its own at its block.
        const std::size_t row = static_cast<std::size_t>(c.clut->width)
                                * static_cast<std::size_t>(gs::bits_per_pixel(c.clut->cpsm)) / 8;
        const auto rows = static_cast<std::uint32_t>(row == 0 ? 0 : c.clut->data.size() / row);

        clut_upload = ImageUpload{
            c.tex0.cbp,
            1,
            c.clut->cpsm,
            0,
            0,
            static_cast<std::uint32_t>(c.clut->width),
            rows,
            c.clut->data
        };
    }

    return interface_run::note_pool(
        c.image, c.tex0, c.texa, used, clut_upload ? &*clut_upload : nullptr
    );
}

bool TexturePool::dump_allowed(Conversion& c) {
    // Only while dumping is a place watched for a texture that changes every tick.
    if (!texture_pack::dumping()) {
        return true;
    }

    const gs::Tex0& tex0 = c.tex0;

    const auto seen = m_live.see(
        std::uint64_t{tex0.tbp0} | (std::uint64_t{tex0.tw} << 20) | (std::uint64_t{tex0.th} << 24)
            | (std::uint64_t{tex0.psm} << 28),
        texture_pack::image_hash(c.image),
        m_tick
    );

    // The place became live now: its earlier dumps are taken back.
    if (!seen.undump.empty()) {
        texture_pack::undump(seen.undump);
        c.taken_back = seen.undump;
        log::info(
            "textures: the upload at block {:#x} ({}x{}) changes every tick; not dumped "
            "({} taken back)",
            tex0.tbp0,
            c.image.width,
            c.image.height,
            seen.undump.size()
        );
    }

    return !seen.live;
}

std::vector<std::uint8_t> TexturePool::extended_raster(const Conversion& c) const {
    const auto [width, height] = c.extent;
    auto extended = c.border.empty() ? std::vector<std::uint8_t>{}
                                     : texture_raster(*c.stored, c.tex0, width, height);

    // Copy into the extended raster the texels each border block's own upload holds.
    for (const auto& block : c.border) {
        // A block with no upload, or in the texture's own upload, is in the raster already.
        if (block.upload == nullptr || block.upload == c.stored) {
            continue;
        }

        const auto& source = block.upload->upload;

        const auto pixels = reinterpret_at(
            source.data,
            source.dpsm,
            source.x,
            source.y,
            source.width,
            source.height,
            source.dbw,
            block.offset,
            gs::kPsmt8,
            16,
            16,
            2
        );

        put_border_block(
            pixels, {block.x, block.y}, c.extent, {c.tex0.width(), c.tex0.height()}, extended
        );
    }

    return extended;
}

void TexturePool::replace_pcsx2(Conversion& c) const {
    const gs::Tex0& tex0 = c.tex0;

    // A region's picture first: PCSX2 names a draw with a region by the region alone.
    if (c.region) {
        c.pcsx2 = pcsx2_pack::replace_region(
            c.image, tex0, c.texa, c.raster, c.colours, c.region, &c.pending
        );
        c.cropped = c.pcsx2;
    }

    // A region's picture was found.
    if (c.pcsx2) {
        return;
    }

    // Else the whole texture's picture, drawn as it is unless crops go over its texels.
    if (c.extent[0] == 0) {
        c.drawn =
            pcsx2_pack::find_drawn(tex0, c.raster, c.colours, AlphaScale::Gs, &c.pending, c.texa);
        c.pcsx2 = static_cast<bool>(c.drawn);
        return;
    }

    c.pcsx2 = pcsx2_pack::replace(c.image, tex0, c.raster, c.colours, AlphaScale::Gs, &c.pending);
    // Crops past the texture's size are drawn over the extended raster.
    const auto extended = extended_raster(c);

    c.cropped = pcsx2_pack::replace_crops(
        c.image, tex0, extended.empty() ? c.raster : extended, c.colours, c.extent, &c.pending
    );

    // The cropped texture is the extent's size: the draw's coordinates shrink to fit.
    if (c.cropped) {
        c.uv_scale =
            {static_cast<float>(tex0.width()) / static_cast<float>(c.extent[0]),
             static_cast<float>(tex0.height()) / static_cast<float>(c.extent[1])};
    }
}

void TexturePool::replace_from_packs(Conversion& c) const {
    // The original, for a dump later (Entry::held): a texture pack of PCSX2's may change `image`.
    c.held = !c.dump ? std::make_shared<const Rgba8Image>(c.image) : nullptr;
    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), at any size: the 2D layer's
    // texture coordinates are fractions of the chip's size, not of the picture's. An animated one
    // gives its frames as well. A pack picture not read yet is read in the background: the
    // original is drawn until then, and end_frame() has the texture converted again.
    c.packed = replace_painted(
        c.image,
        {.interface = true,
         .later = true,
         .dump = c.dump,
         .skip_empty_alpha = c.key.skip_empty_alpha},
        &c.replaced,
        c.painted,
        c.game
    );

    // The texture held for a later dump is the game's own, without the painted cells.
    if (c.held != nullptr && !c.painted.empty()) {
        c.held = std::make_shared<const Rgba8Image>(c.game);
    }

    // PCSX2 names indexed textures with their palette, colour ones without: one needs a CLUT. A
    // texture pack's picture being read wins over it once it is there.
    if (!c.packed && !c.replaced.queued && (c.clut != nullptr || !c.indexed)
        && texture_pack::shown()) {
        replace_pcsx2(c);
    }
}

bool TexturePool::replace_masked(Conversion& c) const {
    // Only an 8-bit texture can be one, and only one the game handed the two pictures of.
    if (gs::bits_per_pixel(c.tex0.psm) != 8) {
        return false;
    }

    const auto layers = masked_pictures::find(c.stored->upload.data);

    // The upload is not a picture the game made of two others.
    if (layers == nullptr) {
        return false;
    }

    // It changes as the player explores, so it is never dumped; its two pictures are.
    c.dump = false;

    const int width = c.tex0.width();
    const int height = c.tex0.height();
    // The two pictures and the mask read as the texture is, from an upload like the game's.
    Stored part = *c.stored;

    part.upload.data = layers->set;
    Rgba8Image set = convert(
        texture_raster(part, c.tex0, width, height),
        c.tex0.psm,
        width,
        height,
        c.colours,
        c.texa,
        AlphaScale::Gs
    );
    part.upload.data = layers->clear;
    Rgba8Image clear = convert(
        texture_raster(part, c.tex0, width, height),
        c.tex0.psm,
        width,
        height,
        c.colours,
        c.texa,
        AlphaScale::Gs
    );
    part.upload.data = layers->from_set;
    const std::vector<std::uint8_t> from_set = texture_raster(part, c.tex0, width, height);

    const texture_pack::Origin origin{.interface = true};
    const bool set_packed = texture_pack::replace(set, origin);
    const bool clear_packed = texture_pack::replace(clear, origin);

    // Without a pack picture of either, the game's own picture is drawn.
    if (!set_packed && !clear_packed) {
        return true;
    }

    Rgba8Image together = masked_pictures::put_together(set, clear, from_set, width, height);

    // A mask that does not fit leaves the game's own picture.
    if (together.pixels.empty()) {
        return true;
    }

    c.image = std::move(together);
    c.packed = true;

    return true;
}

void TexturePool::hold_taken_back(
    const std::vector<std::uint64_t>& taken_back, const Entry& entry
) {
    const std::set<std::uint64_t> back(taken_back.begin(), taken_back.end());

    // Hold each texture the place made earlier whose dump was taken back: only a live, uploaded,
    // unheld, unreplaced texture whose picture is still the one dumped.
    for (Entry& other : m_entries) {
        // The texture's dump was taken back and its picture is still the one dumped.
        if (other.live && other.from_upload && other.held == nullptr && !other.pack_replacement
            && back.contains(other.pack_hash) && &other != &entry
            && texture_pack::image_hash(other.image) == other.pack_hash) {
            other.held = std::make_shared<const Rgba8Image>(other.image);
            other.held_tick = m_tick;
        }
    }
}

TextureHandle TexturePool::add_conversion(Conversion& c) {
    // A built-in's sharper picture of a texture it painted (the key prompts), for a texture no
    // pack replaced.
    std::shared_ptr<const Rgba8Image> sharp =
        !c.packed && !c.cropped && !c.drawn
            ? sharp_upload(c.image, c.painted, c.dump, "the upload at block", c.tex0.tbp0)
            : nullptr;
    const TextureHandle h = add(std::move(c.image), AlphaScale::Gs, "upload");
    auto& entry = m_entries[h - 1];

    entry.sharp = std::move(sharp);
    entry.cropped_replacement = c.cropped;
    entry.pack_replacement = c.packed;
    entry.pcsx2_replacement = c.pcsx2 || c.cropped;
    entry.pcsx2_pending = c.pending;
    entry.uv_scale = c.uv_scale;
    entry.from_upload = true;
    entry.key = c.key;
    entry.pack_hash = c.replaced.hash != 0 ? c.replaced.hash : c.noted;

    // A texture the pack did not replace is held, in case it settles and can be dumped.
    if (!c.packed && c.held != nullptr) {
        entry.held = std::move(c.held);
        entry.held_tick = m_tick;
    }

    // The place's earlier textures taken back from the dump: held too, in case one settles.
    if (!c.taken_back.empty()) {
        hold_taken_back(c.taken_back, entry);
    }

    animate(h, std::move(c.replaced.animation));
    set_blocks(h, std::move(c.replaced.blocks));
    // After set_blocks, which would clear them.
    set_drawn(h, c.drawn);
    entry.pcsx2_drawn = c.drawn.image != nullptr;

    mipmap_bigger_picture(entry, c.tex0.width(), c.tex0.height());
    m_converted.emplace(c.key, h);

    return h;
}

TextureHandle TexturePool::convert_upload(
    const gs::Tex0& tex0, const gs::Texa& texa, const Blend* dump_blend, const gs::Clamp& clamp
) {
    // A texture larger than the chip samples is not converted.
    if (claims_too_much(tex0)) {
        return 0;
    }

    Conversion c(tex0, texa);

    c.stored = upload_at(tex0.tbp0, c.offset);

    // No upload holds the texture's block, so there is nothing to convert.
    if (c.stored == nullptr) {
        return 0;
    }

    // The palette's identity is part of the key; its colours are worked out only for a conversion.
    c.entries = palette_entries(tex0.psm);
    c.indexed = c.entries != 0;
    c.clut = c.indexed ? palette_clut(tex0, c.now) : nullptr;
    find_crop_reach(c);
    c.region = pcsx2_pack::source_region(tex0, clamp);

    // A region a PCSX2 pack may have a picture of is a texture of its own, converted once.
    if (!pcsx2_pack::may_have_region(tex0, texa, c.region)) {
        c.region = {};
    }

    c.key = key_of(c, dump_blend);

    // A texture converted already for the same key is used again.
    if (const TextureHandle found = converted_already(c.key); found != 0) {
        return found;
    }

    // An indexed texture whose colours were not read for crops reads them now; no CLUT gives zeros.
    if (c.indexed && c.colours.empty()) {
        c.colours = c.clut != nullptr
                        ? clut_csm1(c.clut->data, c.clut->cpsm, c.clut->width, c.entries, texa)
                        : std::vector<std::uint32_t>(static_cast<std::size_t>(c.entries), 0);
    }

    c.raster = texture_raster(*c.stored, tex0, tex0.width(), tex0.height());
    c.image =
        convert(c.raster, tex0.psm, tex0.width(), tex0.height(), c.colours, texa, AlphaScale::Gs);

    // A conversion that made no picture makes no texture (convert()).
    if (c.image.pixels.empty()) {
        return 0;
    }

    dump_texture_files(c.image, tex0);
    c.noted = note_conversion(c);
    c.dump = dump_allowed(c);

    // A picture the game made of two others is drawn from the pack's pictures of those two.
    if (!replace_masked(c)) {
        replace_from_packs(c);
    }

    return add_conversion(c);
}

TextureHandle TexturePool::resolve(
    const gs::Tex0& tex0, const gs::Texa& texa, const Blend* dump_blend, const gs::Clamp& clamp
) {
    TextureHandle h = 0;

    // A texture placed at the draw's block wins over an upload there.
    if (auto placed = m_placed.find(tex0.tbp0); placed != m_placed.end()) {
        h = placed->second;
    } else {
        h = convert_upload(tex0, texa, dump_blend, clamp);

        // A pack maker's dump groups the textures the game cycles in one place.
        if (h != 0 && texture_pack::dumping()) {
            watch_cycle(tex0, h);
        }
    }

    // A texture that could not be found is drawn as the placeholder.
    if (h == 0) {
        h = m_placeholder;
    }

    m_entries[h - 1].last_used = m_frame;

    return h;
}

}  // namespace openrac::renderer
