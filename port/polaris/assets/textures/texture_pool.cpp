// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The texture pool (texture_pool.h): its textures kept by their handles, their pictures and
// replacements set, and those not drawn any more dropped at the end of a frame. The rest of it is in
// texture_uploads.cpp, texture_gpu.cpp and texture_fields.cpp.

#include "polaris/assets/textures/texture_pool.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/assets/textures/interface_run.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/sharp_cells.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool_internal.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/format.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {

namespace {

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

// A pack's pictures the keys are drawn from (sharp_cells::PackPictures), as read.
struct PackedKeys {
    std::optional<sharp_cells::Picture> atlas;
    std::optional<sharp_cells::Picture> old;
    std::optional<sharp_cells::Picture> font;
};

// The pack's picture of the older atlas a page names, found by its name; none when the page names
// none or the pack has none.
std::optional<sharp_cells::Picture> packed_old_atlas(const sharp_cells::OldAtlas& old) {
    // A page with no older atlas has none to look for.
    if (old.name == 0) {
        return std::nullopt;
    }

    Rgba8Image image(old.width, old.height);

    // Only a picture the pack has is passed on.
    if (!texture_pack::replace(image, {.interface = true, .dump = false, .name = old.name})) {
        return std::nullopt;
    }

    return sharp_cells::Picture{image.width, image.height, std::move(image.pixels)};
}

// The pack's pictures of the glyph atlas the cells' glyphs come from (the key prompts), which is
// dumped for pack makers like any texture, and of the game font the letters come from. None when
// the pack has neither.
std::optional<PackedKeys> packed_keys(const std::vector<sharp_cells::Found>& cells, bool dump) {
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

    PackedKeys out;

    // The pack's picture of the atlas, when it has one; the call also dumps it when asked.
    if (texture_pack::replace(
            atlas,
            {.interface = true, .dump = dump, .dumped = shown.has_value() ? &*shown : nullptr}
        )) {
        out.atlas = sharp_cells::Picture{atlas.width, atlas.height, std::move(atlas.pixels)};
    } else {
        out.old = packed_old_atlas(with->old);
    }

    out.font = packed_font(*with);

    // Without any of them the keys look as they do without a pack.
    if (!out.atlas && !out.old && !out.font) {
        return std::nullopt;
    }

    return out;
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
// whole texture at any size. A pack gives every key its look with its pictures of the glyph atlas
// (key_prompts.h glyph_atlas) and of the game's font: each key is drawn from them whatever key is
// bound. Without them (and unless `only_packed`) a cell is its sharper picture, or its texels.
void draw_cells(
    Rgba8Image& picture,
    const Rgba8Image& painted,
    const std::vector<sharp_cells::Found>& cells,
    bool dump,
    bool only_packed
) {
    const std::optional<PackedKeys> packed = packed_keys(cells, dump);
    sharp_cells::PackPictures pack;

    // The pictures the pack has.
    if (packed) {
        pack.atlas = packed->atlas ? &*packed->atlas : nullptr;
        pack.old = packed->old ? &*packed->old : nullptr;
        pack.font = packed->font ? &*packed->font : nullptr;
    }

    // Draw each painted cell over the picture.
    for (const sharp_cells::Found& c : cells) {
        Rgba8Image cell = cell_texels(painted, c);

        const std::size_t sharp_size =
            static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.scale)
            * static_cast<std::size_t>(c.h) * static_cast<std::size_t>(c.scale) * 3;

        const bool from_pack =
            packed.has_value() && !c.glyphs.empty() && c.blank.size() == sharp_size;

        // With `only_packed`, a cell the pack does not draw keeps the picture's texels.
        if (!from_pack && only_packed) {
            continue;
        }

        const std::vector<std::uint8_t>& rgb = from_pack ? c.blank : c.sharp;

        // A cell with no RGB picture of the right size stays as its texels.
        if (rgb.size() == sharp_size) {
            cell = sharp_cell(c, cell, rgb);
        }

        // With a pack's pictures, the glyphs are drawn over the blank cell.
        if (from_pack) {
            sharp_cells::draw_glyphs(c, pack, cell.width, cell.height, cell.pixels.data());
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

}  // namespace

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

gpu::Format stored_format(BlockFormat format) {
    // Each block format has its own.
    switch (format) {
        case BlockFormat::Bc7:
            return gpu::Format::Bc7;
        case BlockFormat::Astc4x4:
            return gpu::Format::Astc4;
        case BlockFormat::Bc1:
            return gpu::Format::Bc1;
        case BlockFormat::Bc2:
            return gpu::Format::Bc2;
        case BlockFormat::Bc3:
        case BlockFormat::None:
            break;
    }

    return gpu::Format::Bc3;
}

std::uint64_t hash_bytes(const std::uint8_t* data, std::size_t size) {
    // Eight bytes a step (a byte a step made it one of the render thread's costliest functions on
    // a phone), each word mixed in by a multiply and a rotate, and the whole finished by
    // splitmix64's mix so that every input bit reaches every output bit.
    constexpr std::uint64_t kMul = 0x9E3779B97F4A7C15ull;
    std::uint64_t h = 0xCBF29CE484222325ull ^ (size * kMul);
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
            | (std::uint64_t{key.texa.aem} << 32),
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

// GPU objects are released by release_gpu() while the context exists; by now it may not.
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

    // Without a context (the app in the background) there is no GPU texture to delete.
    if (e.texture.id() != 0 && gpu::ready()) {
        delete_gpu(e);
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

    // A GPU texture made from the image is made again from the picture at its next use.
    if (e.texture.id() != 0 && gpu::ready()) {
        delete_gpu(e);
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

    // A GPU texture made from the image is made again from the blocks at its next use.
    if (e.texture.id() != 0 && gpu::ready()) {
        delete_gpu(e);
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

    // A GPU texture made without the chain is dropped.
    if (e.texture.id() != 0 || !e.frames.empty()) {
        delete_gpu(e);  // made again with its chain at the next use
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

}  // namespace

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
    // The keys drawn from a pack's pictures, over the sharper ones.
    draw_cells(*big, image, painted, dump, true);
    log::info(
        "textures: {} {:#x} drawn from a sharper picture ({}x{})", what, id, big->width, big->height
    );

    return big;
}

TextureHandle TexturePool::ui_image(
    std::uint64_t hash, const Rgba8Image& image, const UiIndexed* indexed, ImageUse use
) {
    const bool effect = use == ImageUse::Effect;

    // An effect's texture is another one, dumped with the world's.
    hash ^= effect ? 0x9E3779B97F4A7C15ull : 0u;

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
        picture,
        {.interface = !effect, .later = true, .opaque = use == ImageUse::Opaque},
        &replaced,
        painted,
        game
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
            ? sharp_upload(image, painted, true, "the 2D image", hash)
            : nullptr;
    const TextureHandle handle =
        add(std::move(picture), AlphaScale::Gs, effect ? "effect image" : "2D image", false, true);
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
        || old.width != upload.width || old.height != upload.height || old.data != upload.data) {
        return false;
    }

    // Even unchanged transfers are ordering events. A later overlapping upload must not hide this
    // one, nor can a placement survive it.
    stored.sequence = ++m_sequence;
    m_placed.erase(upload.dbp);

    return true;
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

    // Frames made for an earlier animation are not this one's. Without a device there is nothing to
    // free.
    for (gpu::Texture& frame : e.frames) {
        // Only while a device is open.
        if (gpu::ready()) {
            frame.release();
        }
    }

    e.frames.clear();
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
    if (e.texture.id() != 0 && gpu::ready()) {
        delete_gpu(e);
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
    return format != BlockFormat::None && gpu::takes(stored_format(format));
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
    // Each texture made of its image for now loses that GPU texture: its next draw makes it again,
    // of its picture when the frame's budget lets it.
    for (Entry& e : m_entries) {
        // Only a live entry whose picture waits.
        if (!e.live || !e.picture_later) {
            continue;
        }

        e.picture_later = false;

        // Without a context (the app in the background) there is no GPU texture to delete.
        if (e.texture.id() != 0 && gpu::ready()) {
            delete_gpu(e);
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
        const std::uint64_t keep = e.passing             ? kKeepPassingFrames
                                   : e.pcsx2_replacement ? kKeepPcsx2Frames
                                                         : kKeepFrames;

        // A live upload, field or passing image used within its keep time stays.
        if (!e.live || !(e.from_upload || e.field || e.passing) || m_frame - e.last_used < keep) {
            continue;
        }

        // Free its GPU texture while the context exists.
        if (e.texture.id() != 0 && gpu::ready()) {
            delete_gpu(e);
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

        // Found by its content until now, with the pack shown or hidden.
        if (e.passing) {
            const auto its = [handle](const auto& image) {
                return image.second == handle;
            };

            std::erase_if(m_ui_images, its);
            std::erase_if(m_ui_game_images, its);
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
