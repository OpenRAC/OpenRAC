// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The texture pool's code (texture_pool.h): textures converted, scaled and uploaded with their mip
// chains, and the replacements asked for along the way: the texture packs, the PCSX2 pack (its
// regions and crops in a texture's key) and the interface runs' notes.

#include "renderer/textures/texture_pool.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/parallel.h"
#include "common/stats.h"
#include "renderer/frame/ui_records.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/textures/interface_run.h"
#include "renderer/textures/masked_pictures.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/sharp_cells.h"
#include "renderer/textures/texture_pack.h"

namespace openrac::renderer {

using namespace openrac::gl;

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

// The bytes of an RGBA8 image of `width` by `height` texels.
std::size_t texel_bytes(int width, int height) {
    constexpr std::size_t kRgba8Bytes = 4;

    return static_cast<std::size_t>(std::max(width, 0))
           * static_cast<std::size_t>(std::max(height, 0)) * kRgba8Bytes;
}

// The bytes of an RGBA8 image with its whole mip chain, each level half the one above down to one
// texel, as glGenerateMipmap makes it.
std::size_t chain_bytes(int width, int height) {
    std::size_t bytes = texel_bytes(width, height);

    // One level a turn, until both sides are a texel.
    while (width > 1 || height > 1) {
        width = std::max(width / 2, 1);
        height = std::max(height / 2, 1);
        bytes += texel_bytes(width, height);
    }

    return bytes;
}

// A rectangle of a picture: its first texel and its size.
struct Place {
    int x;
    int y;
    int w;
    int h;
};

// The offset of texel (x, y) of an RGBA picture `width` wide, in bytes.
std::size_t rgba_offset(int x, int y, int width) {
    return (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
            + static_cast<std::size_t>(x))
           * 4;
}

// The texel of `from` at `f` (in source texels, clamped to its texels) as the two texels either
// side and the second's weight.
struct Taps {
    int first;
    int second;
    double weight;
};

// The taps along a side of `size` texels at `f`, clamped to its texels.
Taps taps_at(double f, int size) {
    const double clamped = std::clamp(f, 0.0, static_cast<double>(size - 1));
    const int first = static_cast<int>(clamped);

    return {first, std::min(first + 1, size - 1), clamped - first};
}

// The four texels of `from` around (x, y) mixed for each channel into the texel `out`.
void mix_texel(const Rgba8Image& from, const Taps& x, const Taps& y, std::uint8_t* out) {
    const auto texel = [&](int sx, int sy, int c) {
        return static_cast<double>(
            from.pixels[rgba_offset(sx, sy, from.width) + static_cast<std::size_t>(c)]
        );
    };

    // Mix the four nearest source texels for each channel.
    for (int c = 0; c < 4; ++c) {
        const double top =
            texel(x.first, y.first, c) * (1 - x.weight) + texel(x.second, y.first, c) * x.weight;
        const double bottom =
            texel(x.first, y.second, c) * (1 - x.weight) + texel(x.second, y.second, c) * x.weight;

        out[c] = static_cast<std::uint8_t>(std::lround(top * (1 - y.weight) + bottom * y.weight));
    }
}

// `from` drawn smoothly over the `place` texels of `to` (RGBA, texel centres to centres).
void put_scaled(Rgba8Image& to, Place place, const Rgba8Image& from) {
    // A source of no size has nothing to draw.
    if (from.width <= 0 || from.height <= 0) {
        return;
    }

    const auto [x, y, w, h] = place;

    // Walk the destination rows inside both the rectangle and `to`.
    for (int ty = std::max(y, 0); ty < std::min(y + h, to.height); ++ty) {
        const Taps down = taps_at((ty - y + 0.5) * from.height / h - 0.5, from.height);

        // Walk the destination texels of this row inside both.
        for (int tx = std::max(x, 0); tx < std::min(x + w, to.width); ++tx) {
            const Taps across = taps_at((tx - x + 0.5) * from.width / w - 0.5, from.width);

            mix_texel(from, across, down, to.pixels.data() + rgba_offset(tx, ty, to.width));
        }
    }
}

// A copy of `pixels` as an image of `width` x `height`.
Rgba8Image image_of(int width, int height, const std::vector<std::uint8_t>& pixels) {
    Rgba8Image image(width, height);

    image.pixels = pixels;

    return image;
}

// The pack's picture of the game font a page names, found by the font as the game made it; none
// when the page names none or the pack does not replace it.
std::optional<sharp_cells::Picture> packed_font(const sharp_cells::Found& with) {
    // A page that names no font has none to replace.
    if (with.font == nullptr) {
        return std::nullopt;
    }

    Rgba8Image game = image_of(with.font->width, with.font->height, with.font->rgba);

    // Only a font the pack replaces is passed on.
    if (!texture_pack::replace(game, {.interface = true, .dump = false})) {
        return std::nullopt;
    }

    return sharp_cells::Picture{game.width, game.height, std::move(game.pixels)};
}

// The glyph atlas the cells' glyphs come from (the key prompts) as the pack draws it: its picture
// of the atlas, dumped for pack makers like any texture, and its picture of the game font the
// letters come from (sharp_cells::packed_atlas). None when the pack has neither.
std::optional<Rgba8Image> packed_atlas(const std::vector<sharp_cells::Found>& cells, bool dump) {
    const auto with = std::find_if(cells.begin(), cells.end(), [](const sharp_cells::Found& c) {
        return c.atlas != nullptr && !c.glyphs.empty();
    });

    // Only a cell with an atlas and glyphs has an atlas to draw.
    if (with == cells.end()) {
        return std::nullopt;
    }

    Rgba8Image atlas = image_of(with->atlas->width, with->atlas->height, with->atlas->pixels);
    // The dump shows the atlas with the game's own parts drawn in (the keys), under its own name.
    std::optional<Rgba8Image> shown;

    // A page with no such picture dumps the atlas itself.
    if (with->shown != nullptr) {
        shown = image_of(with->shown->width, with->shown->height, with->shown->pixels);
    }

    std::optional<sharp_cells::Picture> packed;

    // The pack's picture of the atlas, when it has one; the call also dumps it when asked.
    if (texture_pack::replace(
            atlas,
            {.interface = true, .dump = dump, .dumped = shown.has_value() ? &*shown : nullptr}
        )) {
        packed = sharp_cells::Picture{atlas.width, atlas.height, std::move(atlas.pixels)};
    }

    const std::optional<sharp_cells::Picture> font = packed_font(*with);
    sharp_cells::Picture out;

    // Without a pack atlas or font to draw from there is no packed atlas.
    if (!sharp_cells::packed_atlas(
            cells, packed ? &*packed : nullptr, font ? &*font : nullptr, out
        )) {
        return std::nullopt;
    }

    Rgba8Image drawn(out.width, out.height);

    drawn.pixels = std::move(out.pixels);

    return drawn;
}

// The cell's own texels, copied out of the painted texture.
Rgba8Image cell_texels(const Rgba8Image& painted, const sharp_cells::Found& c) {
    Rgba8Image cell(c.w, c.h);

    // Copy the cell's own texels out of the painted texture, row by row.
    for (int y = 0; y < c.h; ++y) {
        std::copy_n(
            painted.pixels.data() + rgba_offset(c.x, c.y + y, painted.width),
            static_cast<std::size_t>(c.w) * 4,
            cell.pixels.data() + rgba_offset(0, y, c.w)
        );
    }

    return cell;
}

// The cell's RGB picture `rgb`, `c.scale` times as big, with the cell's own opacity.
Rgba8Image sharp_cell(
    const sharp_cells::Found& c, const Rgba8Image& cell, const std::vector<std::uint8_t>& rgb
) {
    Rgba8Image sharp(c.w * c.scale, c.h * c.scale);

    // Copy the RGB of each texel; alpha is set from the cell below.
    for (int y = 0; y < sharp.height; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < sharp.width; ++x) {
            const std::size_t at = rgba_offset(x, y, sharp.width) / 4;

            std::copy_n(rgb.data() + at * 3, 3, sharp.pixels.data() + at * 4);
            sharp.pixels[at * 4 + 3] = cell.pixels[rgba_offset(x / c.scale, y / c.scale, c.w) + 3];
        }
    }

    return sharp;
}

// The painted cells of `painted` (sharp_cells::unpainted) drawn over `picture`, a picture of the
// whole texture at any size. A pack gives every key its look with one picture, its glyph atlas
// (key_prompts.h glyph_atlas): each key is drawn from it whatever key is bound. Without one
// (and unless `only_packed`) a cell is its sharper picture, or its texels.
void draw_cells(
    Rgba8Image& picture,
    const Rgba8Image& painted,
    const std::vector<sharp_cells::Found>& cells,
    bool dump,
    bool only_packed
) {
    const std::optional<Rgba8Image> packed = packed_atlas(cells, dump);
    const Rgba8Image* atlas = packed ? &*packed : nullptr;

    // Draw each painted cell over the picture.
    for (const sharp_cells::Found& c : cells) {
        Rgba8Image cell = cell_texels(painted, c);

        const std::size_t sharp_size =
            static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.scale)
            * static_cast<std::size_t>(c.h) * static_cast<std::size_t>(c.scale) * 3;

        const bool from_atlas =
            atlas != nullptr && !c.glyphs.empty() && c.blank.size() == sharp_size;

        // With `only_packed`, a cell the atlas does not draw keeps the picture's texels.
        if (!from_atlas && only_packed) {
            continue;
        }

        const std::vector<std::uint8_t>& rgb = from_atlas ? c.blank : c.sharp;

        // A cell with no RGB picture of the right size stays as its texels.
        if (rgb.size() == sharp_size) {
            cell = sharp_cell(c, cell, rgb);
        }

        // With the atlas, the glyphs are drawn over the blank cell.
        if (from_atlas) {
            sharp_cells::draw_glyphs(
                c,
                atlas->width,
                atlas->height,
                atlas->pixels.data(),
                cell.width,
                cell.height,
                cell.pixels.data()
            );
        }

        put_scaled(
            picture,
            {c.x * picture.width / painted.width,
             c.y * picture.height / painted.height,
             c.w * picture.width / painted.width,
             c.h * picture.height / painted.height},
            cell
        );
    }
}

// A texture pack's picture of `image` (texture_pack::replace). A texture a built-in painted (the
// key prompts, sharp_cells.h) is looked up as the game made it, so the pack's font fits whatever
// keys are bound, and its painted cells are drawn over the pack's picture (draw_cells). `cells`
// gets the painted cells and `game` the texture as the game made it; both stay empty when it was
// not painted.
bool replace_painted(
    Rgba8Image& image,
    const texture_pack::Origin& origin,
    texture_pack::Replacement* replaced,
    std::vector<sharp_cells::Found>& cells,
    Rgba8Image& game
) {
    std::vector<std::uint8_t> texels;

    // A texture with no painted cells is looked up as it is.
    if (!sharp_cells::unpainted(image.width, image.height, image.pixels.data(), texels, cells)) {
        return texture_pack::replace(image, origin, replaced);
    }

    game = Rgba8Image(image.width, image.height);
    game.pixels = std::move(texels);
    Rgba8Image picture = game;

    // No pack picture for the game's texture leaves it as it is.
    if (!texture_pack::replace(picture, origin, replaced)) {
        return false;
    }

    // The cells go into its texels: its GPU blocks and frames have none of them.
    if (replaced != nullptr) {
        replaced->blocks = nullptr;
        replaced->animation = nullptr;
    }

    draw_cells(picture, image, cells, origin.dump, false);
    image = std::move(picture);

    return true;
}

// The GL format of a texture in `format`'s blocks.
GLenum gl_block_format(BlockFormat format) {
    // Each block format has its own GL format.
    switch (format) {
        case BlockFormat::Bc7:
            return GL_COMPRESSED_RGBA_BPTC_UNORM;
        case BlockFormat::Astc4x4:
            return GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
        case BlockFormat::Bc1:
            return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
        case BlockFormat::Bc2:
            return GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
        case BlockFormat::Bc3:
            return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        // Never uploaded: create_gl checks takes_blocks() first. 0 is GL_NONE.
        case BlockFormat::None:
            return 0;
    }

    return 0;
}

// The levels of `blocks` a texture uploads: its chain when it has one, else the first.
std::size_t block_levels(const CompressedImage& blocks, bool mipmaps) {
    return mipmaps ? blocks.levels.size() : std::min<std::size_t>(blocks.levels.size(), 1);
}

// Their bytes.
std::size_t uploaded_block_bytes(const CompressedImage& blocks, bool mipmaps) {
    std::size_t bytes = 0;

    // Add the bytes of each level that is uploaded.
    for (std::size_t level = 0; level < block_levels(blocks, mipmaps); ++level) {
        bytes += blocks.levels[level].size();
    }

    return bytes;
}

// Proves zero texture alpha leaves the destination colour unchanged for this sampling state.
bool empty_alpha_is_invisible(const gs::Tex0& tex0, const gs::Alpha* blend) {
    // Highlight adds vertex alpha; RGB-only and unknown or unblended draws can display these
    // colours.
    if (!tex0.tcc || tex0.tfx == gs::Tfx::Highlight || blend == nullptr) {
        return false;
    }

    // Source-over is (Cs - Cd) * As + Cd; zero As removes all texture colour (direct.frag).
    // ALPHA selectors use 0 for source colour/alpha and 1 for destination colour (gs::Alpha).
    return blend->a == 0 && blend->b == 1 && blend->c == 0 && blend->d == 1;
}

}  // namespace

std::uint64_t hash_bytes(const std::uint8_t* data, std::size_t size) {
    // Eight bytes a step (a byte a step made it one of the render thread's costliest functions on
    // a phone), each word mixed in by a multiply and a rotate, and the whole finished by
    // splitmix64's mix so that every input bit reaches every output bit.
    constexpr std::uint64_t kMul = 0x9E3779B97F4A7C15ull;
    std::uint64_t h = 0xcbf29ce484222325ull ^ (size * kMul);
    std::size_t i = 0;

    // Mix the data eight bytes at a time.
    for (; i + 8 <= size; i += 8) {
        std::uint64_t w = 0;

        std::memcpy(&w, data + i, 8);
        h = std::rotl(h ^ (w * kMul), 29) * 0xBF58476D1CE4E5B9ull;
    }

    // The last bytes, fewer than eight, are mixed as one zero-padded word.
    if (i < size) {
        std::uint64_t w = 0;

        std::memcpy(&w, data + i, size - i);
        h = std::rotl(h ^ (w * kMul), 29) * 0xBF58476D1CE4E5B9ull;
    }

    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBull;

    return h ^ (h >> 31);
}

std::size_t TexturePool::KeyHash::operator()(const Key& key) const {
    // The highest bit distinguishes draws allowed to omit empty-alpha exports.
    constexpr int kSkipEmptyAlphaShift = 63;

    const std::uint64_t words[] = {
        key.tbp | (std::uint64_t{key.tbw} << 16) | (std::uint64_t{key.tw} << 32)
            | (std::uint64_t{key.th} << 40) | (std::uint64_t{key.psm} << 48)
            | (std::uint64_t{key.cpsm} << 56)
            | (std::uint64_t{key.skip_empty_alpha} << kSkipEmptyAlphaShift),
        key.cbp | (std::uint64_t{key.texa.ta0} << 16) | (std::uint64_t{key.texa.ta1} << 24)
            | (std::uint64_t{key.texa.aem} << 32) | (std::uint64_t{key.generated} << 33),
        key.pixels_hash,
        key.clut_hash,
        key.crop_border_hash,
        key.region,
    };
    return static_cast<std::size_t>(
        hash_bytes(reinterpret_cast<const std::uint8_t*>(words), sizeof(words))
    );
}

TexturePool::TexturePool() {
    // Magenta and black, 8 x 8 texels of 4 x 4: obviously wrong on screen.
    Rgba8Image checker(8, 8);

    // An 8 x 8 checker of 4 x 4 squares, magenta and black, opaque at GS scale.
    for (int y = 0; y < 8; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < 8; ++x) {
            const bool on = ((x / 4) + (y / 4)) % 2 == 0;

            checker.set_texel(x, y, on ? rgba(0xFF, 0x00, 0xFF, 0x80) : rgba(0, 0, 0, 0x80));
        }
    }

    m_placeholder = add(std::move(checker), AlphaScale::Gs, "placeholder");
}

// GL objects are released by release_gl() while the context exists; by now it may not.
TexturePool::~TexturePool() = default;

TextureHandle TexturePool::new_entry() {
    // A freed entry is used again before the list grows.
    if (!m_free.empty()) {
        const TextureHandle h = m_free.back();

        m_free.pop_back();
        return h;
    }

    m_entries.emplace_back();

    return static_cast<TextureHandle>(m_entries.size());
}

TextureHandle TexturePool::add(
    Rgba8Image image, AlphaScale scale, std::string name, bool mipmaps, bool linear
) {
    const TextureHandle h = new_entry();
    Entry& e = m_entries[h - 1];

    e = Entry{};
    e.live = true;
    e.image = std::move(image);
    e.scale = scale;
    e.name = std::move(name);
    e.mipmaps = mipmaps;
    e.linear = linear;
    e.last_used = m_frame;

    return h;
}

void TexturePool::remove(TextureHandle texture) {
    // A handle freed already may belong to a newer texture by now; only a live one is freed.
    if (texture == 0 || texture > m_entries.size() || !m_entries[texture - 1].live) {
        return;
    }

    Entry& e = m_entries[texture - 1];

    // Without a context (the app in the background) there is no GL texture to delete.
    if (e.gl != 0 && gl::loaded()) {
        delete_gl(e);
    }

    // Nothing finds the handle again: a placement, conversion or 2D image of it goes with it.
    std::erase_if(m_placed, [&](const auto& placed) { return placed.second == texture; });
    std::erase_if(m_converted, [&](const auto& converted) { return converted.second == texture; });
    std::erase_if(m_ui_images, [&](const auto& image) { return image.second == texture; });
    std::erase_if(m_ui_game_images, [&](const auto& image) { return image.second == texture; });
    m_field_of_handle.erase(texture);
    e = Entry{};
    m_free.push_back(texture);
}

void TexturePool::set_drawn_picture(
    TextureHandle texture, std::shared_ptr<const Rgba8Image> picture
) {
    // Only a live texture takes a picture; an unknown handle is ignored.
    if (texture == 0 || texture > m_entries.size() || !m_entries[texture - 1].live) {
        return;
    }

    Entry& e = m_entries[texture - 1];

    e.sharp = std::move(picture);

    // A drawn picture's blocks give way to the picture.
    if (e.drawn_blocks) {
        e.blocks = nullptr;
        e.drawn_blocks = false;
    }

    // A GL texture made from the image is made again from the picture at its next use.
    if (e.gl != 0 && gl::loaded()) {
        delete_gl(e);
    }
}

void TexturePool::set_drawn_blocks(
    TextureHandle texture, std::shared_ptr<const CompressedImage> blocks
) {
    // Only a live texture takes blocks; an unknown handle is ignored.
    if (texture == 0 || texture > m_entries.size() || !m_entries[texture - 1].live) {
        return;
    }

    Entry& e = m_entries[texture - 1];

    e.drawn_blocks = blocks != nullptr;
    e.blocks = std::move(blocks);
    e.sharp = nullptr;

    // A GL texture made from the image is made again from the blocks at its next use.
    if (e.gl != 0 && gl::loaded()) {
        delete_gl(e);
    }
}

void TexturePool::set_drawn(TextureHandle texture, const pcsx2_pack::Picture& picture) {
    // Blocks are drawn as they are, with the file's own levels.
    if (picture.blocks != nullptr) {
        set_drawn_blocks(texture, picture.blocks);
        return;
    }

    // Texels are drawn in place of the image; an empty picture changes nothing.
    if (picture.image != nullptr) {
        set_drawn_picture(texture, picture.image);
    }
}

void TexturePool::set_level_picture(TextureHandle texture, const pcsx2_pack::Picture& picture) {
    set_drawn(texture, picture);

    // Only a live texture with a picture has one to let go of.
    if (picture && texture != 0 && texture <= m_entries.size() && m_entries[texture - 1].live) {
        m_entries[texture - 1].gpu_only = true;
    }
}

bool TexturePool::has_mipmaps(TextureHandle texture) const {
    return texture != 0 && texture <= m_entries.size() && m_entries[texture - 1].live
           && m_entries[texture - 1].mipmaps;
}

int TexturePool::replaced_levels(TextureHandle texture) const {
    // A handle that names no live entry has no picture.
    if (texture == 0 || texture > m_entries.size() || !m_entries[texture - 1].live) {
        return 0;
    }

    const Entry& e = m_entries[texture - 1];

    // The game's own texels, or a picture that still waits to be drawn in their place.
    if (e.picture_later
        || (e.sharp == nullptr && !e.pack_replacement && !e.cropped_replacement
            && !e.pcsx2_replacement)) {
        return 0;
    }

    // Blocks bring their own levels.
    if (e.blocks != nullptr) {
        return static_cast<int>(block_levels(*e.blocks, e.mipmaps));
    }

    const Rgba8Image& drawn = e.sharp != nullptr ? *e.sharp : e.image;

    return e.mipmaps ? std::bit_width(static_cast<unsigned>(std::max(drawn.width, drawn.height)))
                     : 1;
}

void TexturePool::mipmap_bigger_picture(Entry& e, int width, int height) {
    const Rgba8Image& drawn = e.sharp != nullptr ? *e.sharp : e.image;

    // Blocks keep their own levels and a field is drawn as it is; a picture no bigger than the
    // texture is not drawn smaller.
    if (e.blocks != nullptr || e.field || (drawn.width <= width && drawn.height <= height)) {
        return;
    }

    e.mipmaps = true;
}

bool TexturePool::ensure_mipmaps(TextureHandle texture) {
    // A handle that names no live entry cannot have mipmaps.
    if (texture == 0 || texture > m_entries.size() || !m_entries[texture - 1].live) {
        return false;
    }

    Entry& e = m_entries[texture - 1];

    // An entry with its chain already needs nothing more.
    if (e.mipmaps) {
        return true;
    }

    // Block textures and fields get no generated chain, nor does a level's picture on the GPU: its
    // texels are gone.
    if (e.blocks != nullptr || e.field || e.picture_gone) {
        return false;
    }

    e.mipmaps = true;

    // A GL texture made without the chain is dropped.
    if (e.gl != 0 || !e.frame_gl.empty()) {
        delete_gl(e);  // made again with its chain at the next use
    }

    return true;
}

namespace {

// A PCSX2-format pack's picture of a `width` x `height` 2D image, by its indices and palette:
// sent as 8-bit indices, or as the top byte of 32-bit words. Empty when the pack has none, or (with
// `pending` set) while it is still being read.
pcsx2_pack::Picture pcsx2_ui_picture(
    int width, int height, const UiIndexed& indexed, bool& pending
) {
    // The indices as 8-bit texels first, then as the top byte of 32-bit words.
    for (const bool high : {false, true}) {
        const auto tex0 = pcsx2_pack::indexed8_tex0(width, height, high);

        // A size PCSX2 never names.
        if (!tex0) {
            continue;
        }

        auto picture = pcsx2_pack::find_drawn(
            *tex0, indexed.indices, indexed.palette, AlphaScale::Gs, &pending
        );

        // The first form found is the picture.
        if (picture) {
            return picture;
        }
    }

    return {};
}

// A built-in's sharper picture of a texture it painted (the key prompts), with the keys drawn from
// a pack's glyph atlas over it; only on the GPU. Null when no page matches. `what` and `id` name
// the texture in the log.
std::shared_ptr<const Rgba8Image> sharp_upload(
    const Rgba8Image& image,
    const std::vector<sharp_cells::Found>& painted,
    bool dump,
    std::string_view what,
    std::uint64_t id
) {
    sharp_cells::Picture picture;

    // Only a texture a page matches has one.
    if (!sharp_cells::picture(image.width, image.height, image.pixels.data(), picture)) {
        return nullptr;
    }

    auto big = std::make_shared<Rgba8Image>();

    big->width = picture.width;
    big->height = picture.height;
    big->pixels = std::move(picture.pixels);
    // The keys drawn from a pack's glyph atlas, over the sharper ones.
    draw_cells(*big, image, painted, dump, true);
    log::info(
        "textures: {} {:#x} drawn from a sharper picture ({}x{})", what, id, big->width, big->height
    );

    return big;
}

}  // namespace

TextureHandle TexturePool::ui_image(
    std::uint64_t hash, const Rgba8Image& image, const UiIndexed* indexed, bool opaque
) {
    // Kept apart while the pack is hidden (texture_pack::set_shown), so both stay made.
    auto& images = texture_pack::shown() ? m_ui_images : m_ui_game_images;

    // A UI image already made for this hash is used again.
    if (const auto found = images.find(hash); found != images.end()) {
        m_entries[found->second - 1].last_used = m_frame;
        return found->second;
    }

    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md): named, as every texture of the
    // 2D layer always was, by the hash of its size and RGBA texels, which the game's image decodes
    // to the same as its upload did; else a PCSX2-format pack's, by its indices and palette (sent
    // as 8-bit indices, or as the top byte of 32-bit words). Its texel coordinates stay fractions
    // of the game's size (the item's), so a picture of any size fits.
    Rgba8Image picture = image;
    texture_pack::Replacement replaced;
    std::vector<sharp_cells::Found> painted;
    Rgba8Image game;

    // A pack picture not read yet is read in the background: the original is drawn, and the image
    // is made again once the picture is kept (end_frame).
    const bool packed = replace_painted(
        picture, {.interface = true, .later = true, .opaque = opaque}, &replaced, painted, game
    );
    // A PCSX2 picture still being read: the original is drawn, and this is converted again once
    // it is ready (end_frame).
    bool pending = false;
    // A PCSX2 picture is drawn as it is, shared with the pack; the image keeps the game's texels.
    pcsx2_pack::Picture drawn;

    // No pack, or one that found it or is reading it, or the pack hidden: no PCSX2 picture is
    // looked for.
    if (!packed && !replaced.queued && indexed != nullptr && texture_pack::shown()) {
        drawn = pcsx2_ui_picture(picture.width, picture.height, *indexed, pending);
    }

    // A built-in's sharper picture of an image it painted (the key prompts), for one no pack
    // replaced.
    std::shared_ptr<const Rgba8Image> sharp =
        !packed && !drawn && !painted.empty()
            ? sharp_upload(image, painted, false, "the 2D image", hash)
            : nullptr;
    const TextureHandle handle = add(std::move(picture), AlphaScale::Gs, "2D image", false, true);
    Entry& entry = m_entries[handle - 1];

    entry.sharp = std::move(sharp);

    entry.pack_replacement = packed;
    entry.pack_queued = replaced.queued;
    entry.pcsx2_replacement = static_cast<bool>(drawn);
    entry.pcsx2_pending = pending && !drawn;
    entry.ui_hash = hash;
    entry.pack_hash = replaced.hash;
    animate(handle, std::move(replaced.animation));
    set_blocks(handle, std::move(replaced.blocks));
    // After set_blocks, which would clear them.
    set_drawn(handle, drawn);
    entry.pcsx2_drawn = drawn.image != nullptr;

    mipmap_bigger_picture(entry, image.width, image.height);
    images.emplace(hash, handle);

    return handle;
}

void TexturePool::place(std::uint32_t tbp, TextureHandle texture) {
    m_placed[tbp] = texture;
}

// ---- Source uploads ----

bool TexturePool::repeat_upload(const ImageUpload& upload) {
    auto found = m_uploads.find(upload.dbp);

    // No upload stored at this base means this one is new.
    if (found == m_uploads.end()) {
        return false;
    }

    Stored& stored = found->second;
    const ImageUpload& old = stored.upload;

    // Any difference in place, shape or bytes means this upload is new.
    if (old.dbw != upload.dbw || old.dpsm != upload.dpsm || old.x != upload.x || old.y != upload.y
        || old.width != upload.width || old.height != upload.height
        || old.generated != upload.generated || old.data != upload.data) {
        return false;
    }

    // Even unchanged transfers are ordering events. A later overlapping upload must not hide this
    // one, nor can a placement survive it.
    stored.sequence = ++m_sequence;
    m_placed.erase(upload.dbp);

    return true;
}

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

void TexturePool::set_picture(
    std::uint32_t block,
    std::uint32_t width_units,
    int width,
    int height,
    std::span<const std::uint8_t> rgba
) {
    // A picture of no size, or with too few bytes, is not kept.
    if (width <= 0 || height <= 0 || rgba.size() < static_cast<std::size_t>(width) * height * 4) {
        return;
    }

    Picture& picture = m_pictures[block];

    picture.width_units = width_units;

    // The first picture at this block makes its entry.
    if (picture.texture == 0) {
        // Kept until forget_picture: neither from_upload nor a field, so end_frame leaves it.
        picture.texture = add(Rgba8Image(width, height), AlphaScale::Gs, "picture");
    }

    Entry& e = m_entries[picture.texture - 1];

    e.last_used = m_frame;

    // A new size needs a new GL texture.
    if (e.image.width != width || e.image.height != height) {
        // Another size: a new GL texture at the next use.
        if (e.gl != 0 && gl::loaded()) {
            delete_gl(e);
        }

        e.gl = 0;
        e.image = Rgba8Image(width, height);
    }

    std::copy_n(rgba.begin(), e.image.pixels.size(), e.image.pixels.begin());
    e.stale = e.gl != 0;
    // What the game uploaded there before is not what the memory holds now.
    m_uploads.erase(block);
    m_placed.erase(block);
}

void TexturePool::forget_picture(std::uint32_t block) {
    const auto found = m_pictures.find(block);

    // No picture at this block means nothing to forget.
    if (found == m_pictures.end()) {
        return;
    }

    const TextureHandle handle = found->second.texture;

    m_pictures.erase(found);
    Entry& e = m_entries[handle - 1];

    // Free the GL texture while GL is loaded.
    if (e.gl != 0 && gl::loaded()) {
        delete_gl(e);
    }

    e = Entry{};
    m_free.push_back(handle);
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
                upload_at(static_cast<std::uint32_t>(address / 512) & 0x3fff, offset);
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

void TexturePool::load_clut(const gs::Tex0& tex0) {
    Clut clut;

    // A CLUT found in memory is kept for its block.
    if (clut_in_memory(tex0, clut)) {
        m_cluts[tex0.cbp] = std::move(clut);
    } else {
        // Nothing there yet: the draws read memory as before (the chip would load whatever it
        // held).
        m_cluts.erase(tex0.cbp);
    }
}

const TexturePool::Clut* TexturePool::palette_clut(const gs::Tex0& tex0, Clut& now) {
    const int entries = palette_entries(tex0.psm);

    // CSM2 is logged and read as CSM1.
    if (tex0.csm) {
        // CSM2 (a CLUT as one row of a larger image, placed by TEXCLUT) is
        // not used by the games read so far.
        log::debug("CSM2 CLUT at block {:#x} read as CSM1", tex0.cbp);
    }

    // The CLUT as last loaded from this block, else as memory holds it now.
    if (auto it = m_cluts.find(tex0.cbp); it != m_cluts.end() && it->second.entries >= entries) {
        return &it->second;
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

TexturePool::Key TexturePool::key_of(const Conversion& c, const gs::Alpha* dump_blend) {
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
        empty_alpha_is_invisible(tex0, dump_blend) && texture_pack::dumping(),
        c.stored->upload.generated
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
    if (c.key.generated || !m_noting || !interface_run::recording()) {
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
    // A texture the game makes anew each tick (a fade, a picture it draws) is not dumped: each
    // tick's would be a file of its own, and no pack can replace them.
    if (c.key.generated) {
        return false;
    }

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
    c.held = !c.dump && !c.key.generated ? std::make_shared<const Rgba8Image>(c.image) : nullptr;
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
        if (other.live && other.from_upload && !other.key.generated && other.held == nullptr
            && !other.pack_replacement && back.contains(other.pack_hash) && &other != &entry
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
    const gs::Tex0& tex0, const gs::Texa& texa, const gs::Alpha* dump_blend, const gs::Clamp& clamp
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
    const gs::Tex0& tex0, const gs::Texa& texa, const gs::Alpha* dump_blend, const gs::Clamp& clamp
) {
    TextureHandle h = 0;

    // A picture (set_picture) is what a draw reads from its block in its format and buffer width,
    // as the movie's sprites do: its rows are the top left of the draw's texture, which can be
    // bigger (Going Commando's strips read 1024 x 1024 over the 512 x 512 picture). The picture's
    // texture holds the picture alone, so the draw's coordinates are scaled to it (uv_scale).
    // Another view of that memory finds no upload there.
    if (auto picture = m_pictures.find(tex0.tbp0); picture != m_pictures.end()) {
        Entry& e = m_entries[picture->second.texture - 1];

        // The picture serves a draw in its format and width that covers at least its size.
        if (tex0.psm == gs::kPsmct32 && tex0.tbw == picture->second.width_units
            && tex0.width() >= e.image.width && tex0.height() >= e.image.height) {
            h = picture->second.texture;
            e.uv_scale =
                {static_cast<float>(tex0.width()) / static_cast<float>(e.image.width),
                 static_cast<float>(tex0.height()) / static_cast<float>(e.image.height)};
        }
    } else if (auto placed = m_placed.find(tex0.tbp0); placed != m_placed.end()) {
        h = placed->second;
    } else {
        h = convert_upload(tex0, texa, dump_blend, clamp);

        // A pack maker's dump groups the textures the game cycles in one place.
        if (h != 0 && !m_entries[h - 1].key.generated && texture_pack::dumping()) {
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

const Rgba8Image& TexturePool::image(TextureHandle texture) const {
    const Entry& e = m_entries[texture - 1];

    // A PCSX2 pack's picture of the whole texture stands for its texels (pcsx2_drawn).
    return e.pcsx2_drawn && e.sharp != nullptr ? *e.sharp : e.image;
}

bool TexturePool::has_cropped_replacement(TextureHandle texture) const {
    return m_entries[texture - 1].cropped_replacement;
}

bool TexturePool::has_pack_replacement(TextureHandle texture) const {
    return m_entries[texture - 1].pack_replacement;
}

bool TexturePool::has_pcsx2_replacement(TextureHandle texture) const {
    return m_entries[texture - 1].pcsx2_replacement;
}

std::array<float, 2> TexturePool::uv_scale(TextureHandle texture) const {
    return m_entries[texture - 1].uv_scale;
}

AlphaScale TexturePool::alpha_scale(TextureHandle texture) const {
    return m_entries[texture - 1].scale;
}

const std::string& TexturePool::name(TextureHandle texture) const {
    return m_entries[texture - 1].name;
}

void TexturePool::animate(
    TextureHandle texture, std::shared_ptr<const texture_pack::Animation> animation
) {
    Entry& e = m_entries[texture - 1];

    // Frames made for an earlier animation are not this one's.
    for (const unsigned& frame : e.frame_gl) {
        // Only frames that were drawn have a texture.
        if (frame != 0 && gl::loaded()) {
            glDeleteTextures(1, &frame);
        }
    }

    e.frame_gl.clear();
    e.animation_started = false;
    // One frame is a still picture: the image is all of it.
    e.animation =
        animation != nullptr && animation->frames.size() > 1 ? std::move(animation) : nullptr;
}

void TexturePool::watch_cycle(const gs::Tex0& tex0, TextureHandle texture) {
    const std::uint64_t hash = m_entries[texture - 1].pack_hash;

    // A texture the pack code never saw has no name to write it under.
    if (hash == 0) {
        return;
    }

    // The base pointer's turn this frame: the HUD sends many pictures through one base pointer a
    // frame, in the same order each frame, so the nth picture there is one place on the screen.
    const unsigned turn = turn_at(tex0.tbp0, hash);
    constexpr int kSizeShift = 20;  // above the base pointer's 14 bits
    constexpr int kPsmShift = 28;   // above the two sides' 4 bits each
    constexpr int kTurnShift = 36;  // above the format's 6 bits

    const std::uint64_t slot = std::uint64_t{tex0.tbp0} | (std::uint64_t{tex0.tw} << kSizeShift)
                               | (std::uint64_t{tex0.th} << (kSizeShift + 4))
                               | (std::uint64_t{tex0.psm} << kPsmShift)
                               | (std::uint64_t{turn} << kTurnShift);
    see_cycle(
        slot,
        hash,
        std::format(
            "base pointer {:#x} ({}x{}, format {:#x})",
            tex0.tbp0,
            tex0.width(),
            tex0.height(),
            tex0.psm
        )
    );
}

void TexturePool::set_replacement(
    TextureHandle texture,
    texture_pack::Replacement replacement,
    std::uint64_t texels_hash,
    std::uint64_t palette_hash
) {
    Entry& e = m_entries[texture - 1];

    e.pack_hash = replacement.hash;

    // Only an upload's conversion is found by its key; the owner's texture keeps the two hashes.
    if (!e.from_upload) {
        e.key.pixels_hash = texels_hash;
        e.key.clut_hash = palette_hash;
    }

    animate(texture, std::move(replacement.animation));
    set_blocks(texture, std::move(replacement.blocks));
}

void TexturePool::set_blocks(TextureHandle texture, std::shared_ptr<const CompressedImage> blocks) {
    Entry& e = m_entries[texture - 1];

    // Blocks of no format, without levels, or of another size than the image are not used.
    if (blocks != nullptr
        && (blocks->format == BlockFormat::None || blocks->levels.empty()
            || blocks->width != e.image.width || blocks->height != e.image.height)) {
        blocks = nullptr;
    }

    // A chain cannot be made from blocks on the GPU (glGenerateMipmap takes no compressed
    // texture): a world texture whose file has one level is RGBA8, with the chain made from it.
    if (blocks != nullptr && e.mipmaps && blocks->levels.size() == 1
        && (blocks->width > 1 || blocks->height > 1)) {
        static bool told = false;

        // Logged once per run.
        if (!told) {
            told = true;
            log::info(
                "texture pack: a KTX2 without mip levels replaces a world texture, so it is kept "
                "as RGBA8 (four times the GPU memory); make such files with basisu -mipmap"
            );
        }

        blocks = nullptr;
    }

    e.blocks = std::move(blocks);

    // A texture already on the GPU is made again, of what it now holds.
    if (e.gl != 0 && gl::loaded()) {
        delete_gl(e);
    }
}

BlockFormat TexturePool::gpu_block_format() {
    // BC7 first: it is what desktop GPUs read; phones without it mostly read ASTC.
    if (takes_blocks(BlockFormat::Bc7)) {
        return BlockFormat::Bc7;
    }

    // ASTC when there is no BC7.
    if (takes_blocks(BlockFormat::Astc4x4)) {
        return BlockFormat::Astc4x4;
    }

    return BlockFormat::None;
}

bool TexturePool::takes_blocks(BlockFormat format) {
    // No context: nothing can be asked, and nothing is uploaded.
    if (!gl::loaded()) {
        return false;
    }

    // Each format has its own GL extension or version check.
    switch (format) {
        case BlockFormat::None:
            return false;
        case BlockFormat::Bc7:
            return gl::has_extension("GL_ARB_texture_compression_bptc")
                   || gl::has_extension("GL_EXT_texture_compression_bptc");
        case BlockFormat::Astc4x4:
            return gl::has_extension("GL_KHR_texture_compression_astc_ldr");
        // The three S3TC formats come together in one extension.
        case BlockFormat::Bc1:
        case BlockFormat::Bc2:
        case BlockFormat::Bc3:
            return gl::has_extension("GL_EXT_texture_compression_s3tc");
    }

    return false;
}

void TexturePool::watch(std::uint64_t slot, TextureHandle texture) {
    const std::uint64_t hash = m_entries[texture - 1].pack_hash;

    // Only while dumping, and only a texture the pack code saw (it has a name to write).
    if (hash == 0 || !texture_pack::dumping()) {
        return;
    }

    // The frames of one animation are one size: a slot shared by textures of other sizes (a
    // block several effects page through) is told apart by size, and by turn as watch_cycle does.
    const Rgba8Image& image = m_entries[texture - 1].image;
    constexpr int kWidthShift = 34;   // above the owner's 33 bits
    constexpr int kHeightShift = 46;  // 12 bits of width below
    constexpr int kTurnShift = 58;    // 12 bits of height below
    constexpr std::uint64_t kSideMask = 0xFFF;

    const std::uint64_t place = slot | (std::uint64_t(image.width) & kSideMask) << kWidthShift
                                | (std::uint64_t(image.height) & kSideMask) << kHeightShift;
    // Apart from the base pointers' slots (watch_cycle), which never reach the top bit.
    constexpr std::uint64_t kOwnerSlots = std::uint64_t{1} << 63;
    constexpr std::uint64_t kTurnMask = 0x1F;
    const std::uint64_t turn = turn_at(place | kOwnerSlots, hash) & kTurnMask;

    see_cycle(place | turn << kTurnShift | kOwnerSlots, hash, m_entries[texture - 1].name);
}

unsigned TexturePool::turn_at(std::uint64_t place, std::uint64_t hash) {
    auto [turn, fresh] = m_slot_turns.try_emplace(place, hash, 0u);

    // A different texture there than the draw before: the next turn.
    if (!fresh && turn->second.first != hash) {
        turn->second = {hash, turn->second.second + 1};
    }

    return turn->second.second;
}

void TexturePool::see_cycle(std::uint64_t slot, std::uint64_t hash, const std::string& where) {
    const auto cycle = m_cycles.see(slot, hash, m_tick);

    // Found cycling: its frames' pictures, from the textures converted from them.
    if (!cycle) {
        return;
    }

    std::vector<const Rgba8Image*> images;
    std::set<std::uint64_t> texels;
    std::set<std::uint64_t> palettes;

    // Find each frame's picture among the live textures.
    for (const std::uint64_t frame : *cycle) {
        const auto found = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& e) {
            return e.live && e.pack_hash == frame;
        });
        images.push_back(found != m_entries.end() ? &found->image : nullptr);

        // What changed between the frames: the texels the game sent, or only their palette.
        if (found != m_entries.end()) {
            texels.insert(found->key.pixels_hash);
            palettes.insert(found->key.clut_hash);
        }
    }

    log::info(
        "textures: {} cycles through {} frames: {}",
        where,
        cycle->size(),
        texels.size() == 1 && palettes.size() > 1 ? "the same texels with new palettes"
                                                  : "texels of their own"
    );
    texture_pack::dump_animated(*cycle, images);
}

// ---- GPU textures ----

unsigned TexturePool::gl_texture(TextureHandle texture) {
    return draw_texture(m_entries[texture - 1], true);
}

std::pair<unsigned, unsigned> TexturePool::prepare_draw_texture(TextureHandle texture) {
    Entry& entry = m_entries[texture - 1];
    const unsigned name = draw_texture(entry, false);

    // A texture drawn from blocks reports its level count.
    if (name == entry.gl && entry.gl_blocks) {
        return {name, static_cast<unsigned>(block_levels(*entry.blocks, entry.mipmaps))};
    }

    // A drawn picture's texture has the picture's size, and its chain is the picture's.
    const Rgba8Image& still =
        entry.sharp != nullptr && !entry.picture_later ? *entry.sharp : entry.image;
    const auto& image =
        name == entry.gl ? still
                         : entry.animation->frames[texture_pack::frame_at(
                               *entry.animation,
                               m_tick >= entry.animation_start ? m_tick - entry.animation_start : 0
                           )];
    return {
        name,
        entry.mipmaps ? std::bit_width(static_cast<unsigned>(std::max(image.width, image.height)))
                      : 1u
    };
}

// Resolves one image for both planned and immediate draws.
void TexturePool::refresh_gl(Entry& e) {
    // A picture's new texels (set_picture), into the texture it already has.
    glBindTexture(GL_TEXTURE_2D, e.gl);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(
        GL_TEXTURE_2D,
        0,
        0,
        0,
        e.image.width,
        e.image.height,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        e.image.pixels.data()
    );

    // The old colours kept for this GL texture are stale now.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->forget(e.gl);
    }

    e.stale = false;
}

unsigned TexturePool::draw_texture(Entry& e, bool used) {
    // A draw that uses the texture marks it used this frame.
    if (used) {
        e.last_used = m_frame;
    }

    // The first use of a texture prepare() did not make: it is made now, inside the frame.
    if (e.gl == 0) {
        create_gl(e);
        release_picture(e);
    } else if (e.stale) {
        refresh_gl(e);
    }

    // A still texture is its one GL texture.
    if (e.animation == nullptr) {
        return e.gl;
    }

    // An animation's clock starts at its first draw.
    if (!e.animation_started) {
        // A texture only prepared, not drawn, does not start the clock.
        if (!used) {
            return e.gl;
        }

        e.animation_start = m_tick;
        e.animation_started = true;
    }

    const std::size_t frame = texture_pack::frame_at(
        *e.animation, m_tick >= e.animation_start ? m_tick - e.animation_start : 0
    );

    // The first frame is the entry's own image.
    if (frame == 0) {
        return e.gl;
    }

    e.frame_gl.resize(e.animation->frames.size() - 1, 0);
    unsigned& made = e.frame_gl[frame - 1];

    // A frame's texture is made at its first draw, as the first frame's is.
    if (made == 0) {
        made = upload_gl(e, e.animation->frames[frame]);
    }

    return made;
}

std::size_t TexturePool::staged_bytes(const Entry& e) {
    // Blocks go as they are, with the levels the texture uploads.
    if (e.blocks != nullptr) {
        return uploaded_block_bytes(*e.blocks, e.mipmaps);
    }

    const Rgba8Image& uploaded = e.sharp != nullptr ? *e.sharp : e.image;

    return texel_bytes(uploaded.width, uploaded.height);
}

std::size_t TexturePool::prepare_bytes(std::span<const TextureHandle> textures) const {
    std::size_t bytes = 0;

    // Each texture without a GL texture yet, as prepare() would make it.
    for (const TextureHandle texture : textures) {
        // 0 is never a texture, and one made already sends nothing.
        if (texture == 0 || m_entries[texture - 1].gl != 0) {
            continue;
        }

        bytes += staged_bytes(m_entries[texture - 1]);
    }

    return bytes;
}

PreparedTextures TexturePool::prepare(std::span<const TextureHandle> textures) {
    PreparedTextures made;
    std::size_t batch_bytes = 0;

    // A level's load sends every picture now, past a frame's budget (kDrawnBytesPerFrame).
    m_preparing = true;

    // Each texture in the order given; one already on the GPU (or given twice) is left alone.
    for (const TextureHandle texture : textures) {
        // 0 is never a texture (texture_pool.h).
        if (texture == 0) {
            continue;
        }

        Entry& e = m_entries[texture - 1];

        // Made already: by a draw, or earlier in this list.
        if (e.gl != 0) {
            continue;
        }

        const std::size_t bytes = staged_bytes(e);

        // The batch is full: the GPU takes it before more is staged (one larger texture alone
        // is a batch of its own).
        if (batch_bytes > 0 && batch_bytes + bytes > kPrepareBatchBytes) {
            glFinish();
            batch_bytes = 0;
            // The GPU takes memory a phone's CPU shares: the pack's cache gives way.
            pcsx2_pack::trim();
        }

        // A new batch begins with this texture.
        if (batch_bytes == 0) {
            ++made.batches;
        }

        create_gl(e);
        ++made.textures;

        // A pack KTX2's blocks are all its levels, as they lie on the GPU.
        if (e.gl_blocks) {
            const std::size_t block_bytes = uploaded_block_bytes(*e.blocks, e.mipmaps);

            batch_bytes += block_bytes;
            made.staged_bytes += block_bytes;
            made.resident_bytes += block_bytes;
            release_picture(e);
            continue;
        }

        const Rgba8Image& uploaded = e.sharp != nullptr ? *e.sharp : e.image;

        batch_bytes += bytes;
        made.staged_bytes += bytes;
        made.resident_bytes += e.mipmaps ? chain_bytes(uploaded.width, uploaded.height) : bytes;
        release_picture(e);
    }

    m_preparing = false;
    glBindTexture(GL_TEXTURE_2D, 0);

    return made;
}

bool TexturePool::picture_waits(const Entry& e) {
    // Only a drawn picture (set_drawn) has the image to draw in its place, and a level's load
    // sends all of them.
    if (m_preparing || (e.sharp == nullptr && !e.drawn_blocks)) {
        return false;
    }

    const std::size_t bytes = staged_bytes(e);

    // Past the frame's budget, unless it is the frame's first picture.
    if (m_drawn_bytes > 0 && m_drawn_bytes + bytes > kDrawnBytesPerFrame) {
        return true;
    }

    m_drawn_bytes += bytes;

    return false;
}

void TexturePool::create_gl(Entry& e) {
    e.gl = 0;
    e.gl_blocks = false;
    e.wrap = 0;  // a new texture repeats (set_wrap)
    e.stale = false;

    // A level picture let go of cannot be sent again: the game's own texture is drawn.
    if (e.picture_gone) {
        e.sharp = nullptr;
        e.blocks = nullptr;
        e.drawn_blocks = false;
        e.gpu_only = false;
        e.picture_gone = false;
    }

    // A picture past this frame's budget: the game's texels for now, the picture in a later frame.
    if (picture_waits(e)) {
        e.gl = upload_gl(e, e.image);
        e.picture_later = true;
        ++m_pictures_waiting;
        return;
    }

    // A pack's blocks, when this GPU takes their format (the context may not be the one the
    // file was transcoded for); else, or when the upload fails, RGBA8 as any other texture.
    if (e.blocks != nullptr) {
        // A drawn picture's blocks of one level cannot give a world texture its chain.
        const bool chain_missing = e.drawn_blocks && e.mipmaps && e.blocks->levels.size() == 1
                                   && (e.blocks->width > 1 || e.blocks->height > 1);

        // Blocks are uploaded when the GPU takes their format and the chain is not missing.
        if (!chain_missing && takes_blocks(e.blocks->format)) {
            e.gl = upload_blocks(e);
        }

        e.gl_blocks = e.gl != 0;

        // Blocks that failed to upload fall back to RGBA8, with a warning.
        if (!e.gl_blocks) {
            static bool told = false;

            // Warned once per run.
            if (!told) {
                told = true;
                log::warn("texture pack: the GPU did not take a picture's blocks; RGBA8 is used");
            }

            // A drawn picture's texels come from its blocks: the image is the game's own.
            if (e.drawn_blocks) {
                e.sharp = std::make_shared<const Rgba8Image>(pcsx2_pack::decode_blocks(*e.blocks));
                e.drawn_blocks = false;
            }

            e.blocks = nullptr;
        }
    }

    // Upload RGBA8 when no blocks were uploaded: the sharper picture when there is one.
    if (e.gl == 0) {
        e.gl = upload_gl(e, e.sharp != nullptr ? *e.sharp : e.image);
    }
}

void TexturePool::release_picture(Entry& e) {
    // Kept for a picture that is not a level's, or that still waits for the GPU (picture_waits).
    if (!e.gpu_only || e.picture_gone || e.gl == 0 || e.picture_later) {
        return;
    }

    // The size stays: the texture's mip levels are counted from it.
    if (e.sharp != nullptr) {
        auto size = std::make_shared<Rgba8Image>();

        size->width = e.sharp->width;
        size->height = e.sharp->height;
        e.sharp = std::move(size);
    }

    // The blocks' level count stays as well.
    if (e.drawn_blocks && e.blocks != nullptr) {
        auto size = std::make_shared<CompressedImage>();

        size->format = e.blocks->format;
        size->width = e.blocks->width;
        size->height = e.blocks->height;
        size->levels.resize(e.blocks->levels.size());
        e.blocks = std::move(size);
    }

    e.picture_gone = true;
}

unsigned TexturePool::upload_gl(const Entry& e, const Rgba8Image& image) {
    unsigned gl = 0;

    glGenTextures(1, &gl);
    glBindTexture(GL_TEXTURE_2D, gl);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);  // rows of whole RGBA8 texels, four bytes each
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        static_cast<GLint>(GL_RGBA8),
        image.width,
        image.height,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        image.pixels.data()
    );

    // 3D geometry's: a mip chain made from the first level (add()).
    if (e.mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }

    set_filters(e, 0);

    return gl;
}

unsigned TexturePool::upload_blocks(const Entry& e) {
    const CompressedImage& blocks = *e.blocks;
    const GLenum internal = gl_block_format(blocks.format);
    const std::size_t levels = block_levels(blocks, e.mipmaps);

    // Errors left by other code are not this upload's.
    while (glGetError() != GL_NO_ERROR) {
    }

    unsigned gl = 0;

    glGenTextures(1, &gl);
    glBindTexture(GL_TEXTURE_2D, gl);

    // Upload each level, every one half the size of the one before.
    for (std::size_t level = 0; level < levels; ++level) {
        const int shift = static_cast<int>(level);

        glCompressedTexImage2D(
            GL_TEXTURE_2D,
            static_cast<GLint>(level),
            internal,
            std::max(blocks.width >> shift, 1),
            std::max(blocks.height >> shift, 1),
            0,
            static_cast<GLsizei>(blocks.levels[level].size()),
            blocks.levels[level].data()
        );
    }

    // A GL error means the GPU refused the blocks: the texture is freed and RGBA8 is used.
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &gl);
        return 0;
    }

    set_filters(e, static_cast<int>(levels));

    return gl;
}

void TexturePool::set_filters(const Entry& e, int levels) {
    // 3D geometry's: a mip chain, sampled trilinear and repeated (add()).
    if (e.mipmaps) {
        // A KTX2's chain ends where its file's does (the GPU made none of it).
        if (levels > 0) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
        }

        glTexParameteri(
            GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR_MIPMAP_LINEAR)
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_REPEAT));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_REPEAT));

        // 1 is no anisotropic filter, which a driver without the extension also has.
        if (m_anisotropy > 1.0f) {
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, m_anisotropy);
        }
    } else {
        // One level, nearest or bilinear as add() said, until a draw sets its own filter.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        const GLint filter = static_cast<GLint>(e.linear ? GL_LINEAR : GL_NEAREST);

        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    }
}

void TexturePool::delete_gl(Entry& e) {
    // The upscaled colours made for this texture are dropped with it.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->forget(e.gl);
    }

    glDeleteTextures(1, &e.gl);
    e.gl = 0;

    // Free every animation frame's GL texture too.
    for (unsigned& frame : e.frame_gl) {
        // Only frames that were drawn have a texture.
        if (frame != 0) {
            // The upscaled colours made for this frame are dropped with it.
            if (m_upscaled_texture_colours) {
                m_upscaled_texture_colours->forget(frame);
            }

            glDeleteTextures(1, &frame);
            frame = 0;
        }
    }
}

// The bound texture `e`'s wrap, set only when it changes: a material clamps or repeats its
// texture as the game's GS setup does, and materials share textures.
void TexturePool::set_wrap(Entry& e, bool repeat_s, bool repeat_t) {
    const std::uint8_t wrap = (repeat_s ? 0 : 1) | (repeat_t ? 0 : 2);

    // An animation's frames are GL textures of their own, each with its wrap: set every time.
    if (e.wrap == wrap && e.animation == nullptr) {
        return;
    }

    const auto mode = [](bool repeat) {
        return static_cast<GLint>(repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    };
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, mode(repeat_s));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, mode(repeat_t));
    e.wrap = wrap;
}

void TexturePool::bind_wrapped(TextureHandle texture, bool repeat_s, bool repeat_t) {
    glBindTexture(GL_TEXTURE_2D, gl_texture(texture));

    // A handle that names an entry gets its wrap mode set.
    if (texture != 0 && texture <= m_entries.size()) {
        set_wrap(m_entries[texture - 1], repeat_s, repeat_t);
    }
}

// ---- Optional colour reconstruction ----

void TexturePool::set_upscaled_texture_colours(std::unique_ptr<UpscaledTextureColours> source) {
    // The old source lets go of its GL objects first.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->release();
    }

    m_upscaled_texture_colours = std::move(source);
}

void TexturePool::clear_upscaled_texture_colours() {
    // Only a source that exists has a cache to clear.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->clear_cache();
    }
}

TexturePool::PreparedTextureColours TexturePool::prepare_texture_colours(
    TextureHandle texture, TextureFilter filter, bool repeat_s, bool repeat_t
) {
    glActiveTexture(GL_TEXTURE0);
    const unsigned source = gl_texture(texture);
    Entry& entry = m_entries[texture - 1];
    unsigned upscaled = 0;

    // Upscaled colours are made only for a filter other than Normal, and not for fields, sharp
    // pictures or blocks.
    if (m_upscaled_texture_colours && filter != TextureFilter::Normal && !entry.field
        && !entry.sharp && !entry.drawn_blocks) {
        glBindTexture(GL_TEXTURE_2D, source);
        set_wrap(entry, repeat_s, repeat_t);
        const unsigned wrap = (repeat_s ? 1u : 0u) | (repeat_t ? 2u : 0u);

        upscaled = m_upscaled_texture_colours
                       ->prepare(source, entry.image.width, entry.image.height, wrap, m_frame);
    }

    return {texture, source, upscaled, repeat_s, repeat_t};
}

void TexturePool::bind_texture_colours(
    const PreparedTextureColours& colours, const Shader& shader
) {
    // With upscaled colours on, their unit gets the upscaled texture, or the source when there is
    // none.
    if (m_upscaled_texture_colours) {
        glActiveTexture(GL_TEXTURE0 + kUpscaledTextureColoursUnit);
        glBindTexture(GL_TEXTURE_2D, colours.upscaled ? colours.upscaled : colours.source);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, colours.source);
    set_wrap(m_entries[colours.texture - 1], colours.repeat_s, colours.repeat_t);
    glUniform1i(shader.uniform("upscaled_texture_colours_ready"), colours.upscaled != 0);
}

void TexturePool::bind_upscaled_texture_colours(
    TextureHandle texture, const Shader& shader, TextureFilter filter, bool repeat_s, bool repeat_t
) {
    const auto colours = prepare_texture_colours(texture, filter, repeat_s, repeat_t);

    // Cache creation uses its compute program. Restore the material before its uniforms.
    if (m_upscaled_texture_colours) {
        shader.use();
    }

    bind_texture_colours(colours, shader);
}

float TexturePool::max_anisotropy() {
    // The filter is an extension every desktop driver has (core since OpenGL 4.6); one without it
    // answers the query with an error and leaves the value alone.
    static float most = -1.0f;

    // Ask GL once per run and keep the answer.
    if (most < 0.0f) {
        // Clear any GL error left over, so the query's own error can be seen.
        while (glGetError() != GL_NO_ERROR) {
        }

        GLfloat value = 1.0f;

        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &value);
        most = glGetError() == GL_NO_ERROR && value >= 1.0f ? value : 1.0f;
    }

    return most;
}

void TexturePool::set_anisotropy(float samples) {
    samples = std::clamp(samples, 1.0f, max_anisotropy());

    // The same setting needs no change.
    if (samples == m_anisotropy) {
        return;
    }

    m_anisotropy = samples;

    // Set the new level on every mipmapped GL texture.
    for (const Entry& e : m_entries) {
        // Only live textures with a chain and a GL texture use anisotropy.
        if (e.live && e.mipmaps && e.gl != 0) {
            glBindTexture(GL_TEXTURE_2D, e.gl);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, m_anisotropy);
        }
    }

    glBindTexture(GL_TEXTURE_2D, 0);
}

void TexturePool::release_gl() {
    // The upscaled colours' GL objects go first.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->release();
    }

    // Free every entry's GL texture; the entries stay.
    for (Entry& e : m_entries) {
        // Only an entry with a GL texture has one to free.
        if (e.gl != 0) {
            glDeleteTextures(1, &e.gl);
            e.gl = 0;
        }

        // An animation's frames, those that were drawn.
        for (unsigned& frame : e.frame_gl) {
            // Only frames that were drawn have a texture.
            if (frame != 0) {
                glDeleteTextures(1, &frame);
                frame = 0;
            }
        }
    }
}

// ---- Texture retirement ----

void TexturePool::note_pcsx2_cache() const {
    // Only in a capture, and only with a pack.
    if (!stats::enabled() || !pcsx2_pack::enabled()) {
        return;
    }

    constexpr double kMegabyte = 1024.0 * 1024.0;
    const pcsx2_pack::CacheStats cache = pcsx2_pack::cache_stats();

    stats::gauge("pcsx2 pack cache MB", static_cast<double>(cache.bytes) / kMegabyte);
    stats::gauge("pcsx2 pack cache limit MB", static_cast<double>(cache.limit) / kMegabyte);
    stats::gauge("pcsx2 pack pictures cached", static_cast<double>(cache.pictures));
    stats::gauge("pcsx2 pack pictures queued", static_cast<double>(cache.queued));
    stats::gauge("pcsx2 pack pictures read", static_cast<double>(cache.read));
    std::size_t drawn_blocks = 0;
    std::size_t replaced = 0;

    // Count the live textures drawn from PCSX2 blocks, and those PCSX2 replaced.
    for (const Entry& e : m_entries) {
        drawn_blocks += e.live && e.drawn_blocks ? 1 : 0;
        replaced += e.live && e.pcsx2_replacement ? 1 : 0;
    }

    stats::gauge("pcsx2 pack textures in blocks", static_cast<double>(drawn_blocks));
    stats::gauge("pcsx2 pack textures replaced", static_cast<double>(replaced));
}

void TexturePool::forget_conversion(const Key& key, TextureHandle handle) {
    // Only if the conversion still names this entry: one made again since has the same key.
    if (const auto found = m_converted.find(key);
        found != m_converted.end() && found->second == handle) {
        m_converted.erase(found);
    }
}

void TexturePool::forget_now_kept() {
    // Find the textures drawn as their originals whose pack pictures are now kept.
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        Entry& e = m_entries[i];
        const auto handle = static_cast<TextureHandle>(i + 1);

        // A live upload not replaced, with a pack hash whose picture is kept now: its conversion
        // is forgotten, so the next use converts it again.
        if (e.live && e.from_upload && !e.pack_replacement && e.pack_hash != 0
            && texture_pack::is_kept(e.pack_hash)) {
            forget_conversion(e.key, handle);
        } else if (e.live && e.pack_queued && texture_pack::is_kept(e.pack_hash)) {
            // A 2D image whose picture was read in the background: made again at its next use.
            e.pack_queued = false;

            // Only while the image's hash still names this entry.
            if (const auto found = m_ui_images.find(e.ui_hash);
                found != m_ui_images.end() && found->second == handle) {
                m_ui_images.erase(found);
            }
        }
    }
}

void TexturePool::remake_waiting_pictures() {
    // Each texture made of its image for now loses that GL texture: its next draw makes it again,
    // of its picture when the frame's budget lets it.
    for (Entry& e : m_entries) {
        // Only a live entry whose picture waits.
        if (!e.live || !e.picture_later) {
            continue;
        }

        e.picture_later = false;

        // Without a context (the app in the background) there is no GL texture to delete.
        if (e.gl != 0 && gl::loaded()) {
            delete_gl(e);
        }
    }

    m_pictures_waiting = 0;
}

void TexturePool::remake_pcsx2_waiting() {
    int remade = 0;

    // Walk on from where the last frame stopped, at most kPcsx2RemakesPerFrame textures.
    for (; m_pcsx2_cursor < m_entries.size() && remade < kPcsx2RemakesPerFrame; ++m_pcsx2_cursor) {
        Entry& e = m_entries[m_pcsx2_cursor];

        // Only a live texture waiting for its PCSX2 picture is remade.
        if (!e.live || !e.pcsx2_pending) {
            continue;
        }

        e.pcsx2_pending = false;
        ++remade;
        const auto handle = static_cast<TextureHandle>(m_pcsx2_cursor + 1);

        // An upload's conversion is forgotten, so its next use converts it again.
        if (e.from_upload) {
            forget_conversion(e.key, handle);
        } else if (const auto found = m_ui_images.find(e.ui_hash);
                   found != m_ui_images.end() && found->second == handle) {
            m_ui_images.erase(found);
        }
    }

    m_pcsx2_checking = m_pcsx2_cursor < m_entries.size();
}

void TexturePool::rest_field(Entry& e, TextureHandle handle) {
    // A field nobody drew with for a while is made again if its glyphs come back. Kept for good,
    // every content a text texture ever had would take a field four times its size.
    if (auto it = m_distance_fields.find(e.field_hash);
        it != m_distance_fields.end() && it->second == handle) {
        m_distance_fields.erase(it);
    }

    // Its texels rest a while, in case the text comes back (kRestingFields).
    if (m_resting_fields.size() == kRestingFields) {
        m_resting_fields.erase(m_resting_fields.begin());
    }

    m_resting_fields.push_back({e.field_hash, std::move(e.image), std::move(e.name)});
    std::erase_if(m_field_of_handle, [&](const auto& seen) {
        return seen.second.second == handle;
    });
}

void TexturePool::retire_unused() {
    // Retire the textures not used for a while.
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        Entry& e = m_entries[i];
        // A PCSX2 picture stays longer: making it again is a big upload, where the game's own
        // texture is a small one.
        const std::uint64_t keep = e.pcsx2_replacement ? kKeepPcsx2Frames : kKeepFrames;

        // A live upload or field used within its keep time stays.
        if (!e.live || !(e.from_upload || e.field) || m_frame - e.last_used < keep) {
            continue;
        }

        // Free its GL texture while GL is loaded.
        if (e.gl != 0 && gl::loaded()) {
            delete_gl(e);
        }

        const auto handle = static_cast<TextureHandle>(i + 1);

        // Only its own: a conversion made again since (end_frame()) has the same key.
        if (e.from_upload) {
            forget_conversion(e.key, handle);
        }

        // A field unused for a while is forgotten; its texels rest in case its text comes back.
        if (e.field) {
            rest_field(e, handle);
        }

        // The handle goes to the next conversion, and the field found by it (distance_field) with
        // it: otherwise a glyph page of the same size whose sparse texels sample the same would be
        // drawn with this one's field (the HUD's digits as letters, or as nothing).
        m_field_of_handle.erase(handle);
        e = Entry{};
        m_free.push_back(handle);
    }
}

void TexturePool::end_frame() {
    ++m_frame;
    m_slot_turns.clear();
    m_drawn_bytes = 0;

    // Pictures that waited for this frame's budget are made at their next draw.
    if (m_pictures_waiting > 0) {
        remake_waiting_pictures();
    }

    // The pack shown or hidden since: every upload is converted again at its next use, and the
    // old conversions retire when unused.
    if (const std::uint64_t version = texture_pack::shown_version(); version != m_shown_version) {
        m_shown_version = version;
        m_converted.clear();
    }

    // Pack pictures read in the background since: the uploads drawn as their originals meanwhile
    // are converted again at their next use.
    if (const std::uint64_t version = texture_pack::kept_version(); version != m_pack_version) {
        m_pack_version = version;
        forget_now_kept();
    }

    // PCSX2 pack pictures read in the background since: what was drawn as the original is converted
    // again at its next use. A few a frame (kPcsx2RemakesPerFrame): each is an upload of a big
    // picture to the GPU, and many in one frame would hitch.
    if (const std::uint64_t version = pcsx2_pack::ready_version(); version != m_pcsx2_version) {
        m_pcsx2_version = version;
        m_pcsx2_cursor = 0;
        m_pcsx2_checking = true;
    }

    // Remake a few of the PCSX2 textures still waiting for their pictures.
    if (m_pcsx2_checking) {
        remake_pcsx2_waiting();
    }

    note_pcsx2_cache();
    retire_unused();
}

std::size_t TexturePool::size() const {
    return static_cast<std::size_t>(
        std::count_if(m_entries.begin(), m_entries.end(), [](const Entry& e) { return e.live; })
    );
}

}  // namespace openrac::renderer

namespace openrac::renderer {

namespace {

// Runs body(begin, end) over [0, n) in bands, on the threads of common/parallel.h.
void in_bands(int n, const std::function<void(int, int)>& body) {
    constexpr int kBands = 16;

    parallel::for_each(kBands, [&](std::size_t band) {
        const int begin =
            static_cast<int>(static_cast<long long>(n) * static_cast<int>(band) / kBands);
        const int end =
            static_cast<int>(static_cast<long long>(n) * (static_cast<int>(band) + 1) / kBands);

        // A band with no rows is not run.
        if (begin < end) {
            body(begin, end);
        }
    });
}

// The index of texel (x, y) of a grid `w` wide.
std::size_t grid_index(int x, int y, int w) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
}

// The texels of a grid `w` x `h`.
std::size_t cells(int w, int h) {
    return static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
}

// A value of 0 to 1 as a byte, 0 to 255, rounded half up.
std::uint8_t unit_byte(float value) {
    return static_cast<std::uint8_t>(std::floor(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f));
}

// The squared distance of every texel to the nearest set texel of its own column, capped at
// `far`, into `column`: down, then up, a band of columns on each thread.
void column_distances(
    const std::vector<std::uint8_t>& inside,
    std::array<int, 2> size,
    int far,
    std::vector<int>& column
) {
    const auto [w, h] = size;

    in_bands(w, [&](int x0, int x1) {
        std::vector<int> run(static_cast<std::size_t>(x1 - x0), far);
        // One row of the band's columns: each run counts the rows since the last set texel, capped
        // at far, and `keep` puts it in the column.
        const auto pass = [&](int y, const auto& keep) {
            // Walk the columns of this band.
            for (int x = x0; x < x1; ++x) {
                const std::size_t i = grid_index(x, y, w);
                int& r = run[static_cast<std::size_t>(x - x0)];
                r = inside[i] ? 0 : std::min(r + 1, far);
                keep(column[i], r);
            }
        };

        // Down each column.
        for (int y = 0; y < h; ++y) {
            pass(y, [](int& c, int r) { c = r; });
        }
        std::fill(run.begin(), run.end(), far);

        // Up each column: the same from below, keeping the nearer, squared.
        for (int y = h - 1; y >= 0; --y) {
            pass(y, [](int& c, int r) {
                const int dy = std::min(c, r);
                c = dy * dy;
            });
        }
    });
}

// The distance along a row of `w` columns to the nearest column with a set texel within reach,
// capped at `far`, into `gap`.
void row_gaps(const int* row, int w, int far, std::vector<int>& gap) {
    int last = far;

    // Left to right: the distance to the nearest column with a set texel within reach.
    for (int x = 0; x < w; ++x) {
        last = row[x] < far * far ? 0 : std::min(last + 1, far);
        gap[static_cast<std::size_t>(x)] = last;
    }

    last = far;

    // Right to left: the same, keeping the nearer.
    for (int x = w - 1; x >= 0; --x) {
        last = row[x] < far * far ? 0 : std::min(last + 1, far);
        gap[static_cast<std::size_t>(x)] = std::min(gap[static_cast<std::size_t>(x)], last);
    }
}

// The least dx^2 + column distance of texel `x` of `row` (`w` wide) within `reach`.
int nearest_in_row(const int* row, int x, int w, int reach) {
    int best = row[x];

    // Try each column offset until dx^2 alone is past the best found.
    for (int dx = 1; dx <= reach && dx * dx < best; ++dx) {
        // The column to the left, when inside the grid.
        if (x >= dx) {
            best = std::min(best, dx * dx + row[x - dx]);
        }

        // The column to the right, when inside the grid.
        if (x + dx < w) {
            best = std::min(best, dx * dx + row[x + dx]);
        }
    }

    return best;
}

// The squared distance of every texel to the nearest texel where `inside` is set, exact up to
// `reach` texels; a farther one is (reach + 1)^2, only known to be farther. The field needs no more
// (its value is clamped there), and bounding it costs a few operations a texel where the full
// transform (Felzenszwalb and Huttenlocher) took about 20 ms for a 1024 x 512 field. A texel's
// distance is the least dx^2 + dy^2 over the set texels, so the columns' nearest dy^2 first, then
// the least dx^2 + column within reach along each row: whole numbers, the same as the full one.
std::vector<float> distance_2d(const std::vector<std::uint8_t>& inside, int w, int h, int reach) {
    const int far = reach + 1;
    std::vector<int> column(cells(w, h));

    column_distances(inside, {w, h}, far, column);
    // Rows, a band of them on each thread.
    std::vector<float> grid(cells(w, h));

    in_bands(h, [&](int y0, int y1) {
        std::vector<int> gap(static_cast<std::size_t>(w));  // to the nearest column within reach

        // Walk the rows of this band.
        for (int y = y0; y < y1; ++y) {
            const int* row = &column[grid_index(0, y, w)];

            row_gaps(row, w, far, gap);

            // For each texel, the least dx^2 + column distance within reach; with no column within
            // reach the texel stays at the far value.
            for (int x = 0; x < w; ++x) {
                const int best = gap[static_cast<std::size_t>(x)] == far
                                     ? row[x]
                                     : nearest_in_row(row, x, w, reach);

                grid[grid_index(x, y, w)] = static_cast<float>(best);
            }
        }
    });

    return grid;
}

// A source picture's alpha, read clamped to its edges.
struct AlphaSource {
    const Rgba8Image& src;

    [[nodiscard]] float alpha(int x, int y) const {
        x = std::clamp(x, 0, src.width - 1);
        y = std::clamp(y, 0, src.height - 1);
        return static_cast<float>(src.pixels[grid_index(x, y, src.width) * 4 + 3]);
    }
};

// The highest alpha in the 5 x 5 neighbourhood of source texel (x, y).
float neighbourhood_alpha(const AlphaSource& source, int x, int y) {
    float m = 0.0f;

    // Walk the neighbourhood's rows.
    for (int dy = -2; dy <= 2; ++dy) {
        // Walk the neighbourhood's texels in this row.
        for (int dx = -2; dx <= 2; ++dx) {
            m = std::max(m, source.alpha(x + dx, y + dy));
        }
    }

    return m;
}

// For each source texel, the highest alpha in its 5 x 5 neighbourhood.
std::vector<float> local_alpha(const AlphaSource& source) {
    const Rgba8Image& src = source.src;
    std::vector<float> local(cells(src.width, src.height));

    // Walk the rows of the source.
    for (int y = 0; y < src.height; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < src.width; ++x) {
            local[grid_index(x, y, src.width)] = neighbourhood_alpha(source, x, y);
        }
    }

    return local;
}

// The Catmull-Rom cubic's four weights at `t`.
std::array<float, 4> cubic_weights(float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;

    return {
        (-t3 + 2.0f * t2 - t) * 0.5f,
        (3.0f * t3 - 5.0f * t2 + 2.0f) * 0.5f,
        (-3.0f * t3 + 4.0f * t2 + t) * 0.5f,
        (t3 - t2) * 0.5f
    };
}

// The alpha read through a Catmull-Rom cubic, not the bilinear filter: a bilinear edge bends at
// every source texel, so a 16-pixel glyph drawn large gets lumpy curves (the save list's planet
// names). The cubic's curves are smooth across texels, and it passes through every texel, so thin
// strokes, accents and the TM sign keep their weight.
float smooth_alpha(const AlphaSource& source, int x0, int y0, float fx, float fy) {
    const std::array<float, 4> wx = cubic_weights(fx);
    const std::array<float, 4> wy = cubic_weights(fy);
    float sum = 0.0f;

    // Mix four rows of four texels with the cubic's weights.
    for (int j = 0; j < 4; ++j) {
        float row = 0.0f;

        // One row of four texels.
        for (int i = 0; i < 4; ++i) {
            row += wx[static_cast<std::size_t>(i)] * source.alpha(x0 - 1 + i, y0 - 1 + j);
        }

        sum += wy[static_cast<std::size_t>(j)] * row;
    }

    return sum;
}

// A field's shape at its scale: R (the glyph's own opacity), and which texels are inside.
struct FieldShape {
    Rgba8Image out;
    std::vector<std::uint8_t> inside;
    std::vector<std::uint8_t> outside;
};

// A field texel's position in the source: its top-left source texel and its weights.
struct SourcePoint {
    int x0;
    int y0;
    float fx;
    float fy;
};

// What a field texel's shape is made from: the source, its texels' neighbourhood alpha and the
// alpha of opaque.
struct ShapeSource {
    AlphaSource source;
    const std::vector<float>& local;
    float opaque;
};

// The glyph's own opacity at `p` (R), and whether the texel is inside the shape.
std::pair<float, bool> shape_at(const ShapeSource& s, const SourcePoint& p) {
    const Rgba8Image& src = s.source.src;

    const auto local_at = [&](int x, int y) {
        x = std::clamp(x, 0, src.width - 1);
        y = std::clamp(y, 0, src.height - 1);
        return s.local[grid_index(x, y, src.width)];
    };
    const auto [x0, y0, fx, fy] = p;
    // Only the alpha is filtered: the field is made from it alone.
    const float a00 = s.source.alpha(x0, y0);
    const float a10 = s.source.alpha(x0 + 1, y0);
    const float a01 = s.source.alpha(x0, y0 + 1);
    const float a11 = s.source.alpha(x0 + 1, y0 + 1);
    const float alpha = smooth_alpha(s.source, x0, y0, fx, fy);
    // R: the glyph's own opacity here, from the nearest opaque-enough texel of the four (so it
    // holds up to the edge instead of fading with the filter), 0..1 as 0..255.
    const float near_alpha = std::max(std::max(a00, a10), std::max(a01, a11));

    const float near_local =
        (local_at(x0, y0) * (1.0f - fx) + local_at(x0 + 1, y0) * fx) * (1.0f - fy)
        + (local_at(x0, y0 + 1) * (1.0f - fx) + local_at(x0 + 1, y0 + 1) * fx) * fy;
    const float edge = std::max(near_local * 0.5f, s.opaque / 32.0f);

    const float own =
        alpha >= edge ? std::max(alpha, std::min(near_alpha, alpha * 2.0f)) : near_alpha;

    return {own, alpha >= edge};
}

// The field's shape at `scale` times the source: the glyphs' shape is at least half as opaque as
// the glyph is nearby (a source texel's 5 x 5 neighbourhood), so a font that fades its glyphs
// downwards in their alpha keeps its lower part and one that does not keeps its weight; below a
// 32nd of opaque is always outside.
FieldShape field_shape(const Rgba8Image& src, int scale, float opaque) {
    const int w = src.width * scale;
    const int h = src.height * scale;
    const AlphaSource source{src};
    const std::vector<float> local = local_alpha(source);
    const ShapeSource shape_source{source, local, opaque};

    FieldShape shape{
        Rgba8Image(w, h),
        std::vector<std::uint8_t>(cells(w, h)),
        std::vector<std::uint8_t>(cells(w, h))
    };
    // Each field column's left source column and weight, the same in every row.
    std::vector<int> column0(static_cast<std::size_t>(w));
    std::vector<float> column_weight(static_cast<std::size_t>(w));

    // Each output column's left source column and weight, the same in every row.
    for (int x = 0; x < w; ++x) {
        const float sx = (static_cast<float>(x) + 0.5f) / static_cast<float>(scale) - 0.5f;

        column0[static_cast<std::size_t>(x)] = static_cast<int>(std::floor(sx));
        column_weight[static_cast<std::size_t>(x)] = sx - std::floor(sx);
    }

    in_bands(h, [&](int band_begin, int band_end) {
        // Make each output row of the band from the cubic filter of the alpha.
        for (int y = band_begin; y < band_end; ++y) {
            const float sy = (static_cast<float>(y) + 0.5f) / static_cast<float>(scale) - 0.5f;
            const int y0 = static_cast<int>(std::floor(sy));
            const float fy = sy - static_cast<float>(y0);

            // Walk the texels of this output row.
            for (int x = 0; x < w; ++x) {
                const std::size_t i = grid_index(x, y, w);
                const auto [own, in] = shape_at(
                    shape_source,
                    {column0[static_cast<std::size_t>(x)],
                     y0,
                     column_weight[static_cast<std::size_t>(x)],
                     fy}
                );

                shape.out.pixels[i * 4 + 0] = unit_byte(own / opaque);
                shape.out.pixels[i * 4 + 1] = 0;
                shape.out.pixels[i * 4 + 2] = 0;
                shape.inside[i] = in;
                shape.outside[i] = !in;
            }
        }
    });

    return shape;
}

// The field's alpha (A) from the shape's two distances: 0.5 at the edge, `scale` field texels a
// source texel.
void field_alpha(FieldShape& field, int scale) {
    const int w = field.out.width;
    const int h = field.out.height;
    const float spread = 2.0f * static_cast<float>(scale);  // two source texels either side
    const std::vector<float> to_inside = distance_2d(field.inside, w, h, 2 * scale);
    const std::vector<float> to_outside = distance_2d(field.outside, w, h, 2 * scale);

    in_bands(h, [&](int band_begin, int band_end) {
        // Turn the two distances into the field's alpha, 0.5 at the edge.
        for (std::size_t i = grid_index(0, band_begin, w); i < grid_index(0, band_end, w); ++i) {
            const float signed_distance =
                field.inside[i] ? std::sqrt(to_outside[i]) : -std::sqrt(to_inside[i]);
            const float value = 0.5f + signed_distance / (2.0f * spread);
            field.out.pixels[i * 4 + 3] = unit_byte(value);
        }
    });
}

// The hash of `src`'s whole contents: its size, its alpha scale (`full`) and its texels.
std::uint64_t content_hash(const Rgba8Image& src, bool full) {
    const std::uint64_t shape = static_cast<std::uint64_t>(src.width) << 32
                                | static_cast<std::uint64_t>(src.height) << 1 | (full ? 1u : 0u);

    return hash_bytes(src.pixels.data(), src.pixels.size()) ^ (shape * 0x9E3779B97F4A7C15ull);
}

// A sample of about 256 texels spread over `src`, hashed FNV-1a style with its size.
std::uint64_t texel_sample(const Rgba8Image& src) {
    std::uint64_t sample =
        static_cast<std::uint64_t>(src.width) * 65'536 + static_cast<std::uint64_t>(src.height);
    const std::size_t step = std::max<std::size_t>(4, src.pixels.size() / 256 / 4 * 4);

    // Sample about 256 texels spread over the source, hashed FNV-1a style.
    for (std::size_t i = 0; i < src.pixels.size(); i += step) {
        std::uint32_t texel_word = 0;

        std::memcpy(&texel_word, &src.pixels[i], 4);
        sample = (sample ^ texel_word) * 1099511628211ull;
    }

    return sample;
}

}  // namespace

TextureHandle TexturePool::distance_field(TextureHandle source) {
    const Rgba8Image& src = image(source);

    // A source of no size has no field; it is drawn as it is.
    if (src.width <= 0 || src.height <= 0) {
        return source;
    }

    // Looked up first by the handle and a sample of its texels (cheap: this runs for every text
    // draw), then by the source's whole contents: the pool gives the same glyph page a new handle
    // whenever it converts the page again, and a field keyed by handle alone would be made again
    // each time, about 15 ms of CPU for a 256 x 128 page (measured). The full field is made only
    // for new contents.
    const std::uint64_t sample = texel_sample(src);

    // The same handle with the same sample reuses its field.
    if (auto seen = m_field_of_handle.find(source);
        seen != m_field_of_handle.end() && seen->second.first == sample) {
        m_entries[seen->second.second - 1].last_used = m_frame;
        return seen->second.second;
    }

    const std::uint64_t hash = content_hash(src, alpha_scale(source) == AlphaScale::Full);

    // A field already made for the same contents is used again.
    if (auto it = m_distance_fields.find(hash); it != m_distance_fields.end()) {
        m_field_of_handle[source] = {sample, it->second};
        m_entries[it->second - 1].last_used = m_frame;
        return it->second;
    }

    // Dropped a little while ago: its texels are kept.
    const auto resting = std::find_if(
        m_resting_fields.begin(), m_resting_fields.end(), [hash](const RestingField& field) {
            return field.hash == hash;
        }
    );

    // A field dropped a little while ago comes back without being made again.
    if (resting != m_resting_fields.end()) {
        RestingField field = std::move(*resting);

        m_resting_fields.erase(resting);
        return add_field(std::move(field.image), std::move(field.name), hash, sample, source);
    }

    // Timed apart in a capture: the HUD's frame that makes one is a hitch.
    const stats::Scope timing("distance field");
    constexpr int kScale = 4;
    const float opaque = alpha_scale(source) == AlphaScale::Full ? 255.0f : 128.0f;
    FieldShape field = field_shape(src, kScale, opaque);

    field_alpha(field, kScale);
    ++m_fields_made;

    return add_field(
        std::move(field.out), name(source) + " (distance field)", hash, sample, source
    );
}

TextureHandle TexturePool::add_field(
    Rgba8Image image,
    std::string name,
    std::uint64_t hash,
    std::uint64_t sample,
    TextureHandle source
) {
    const TextureHandle handle = add(std::move(image), AlphaScale::Full, std::move(name));

    m_entries[handle - 1].field = true;
    m_entries[handle - 1].field_hash = hash;
    m_distance_fields.emplace(hash, handle);
    m_field_of_handle[source] = {sample, handle};

    return handle;
}

}  // namespace openrac::renderer
