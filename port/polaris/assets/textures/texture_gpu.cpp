// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pool's textures on the graphics card (TexturePool): made within the frame's budget, bound, and
// given back.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <utility>
#include <vector>

#include "common/log.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/assets/textures/texture_pool_internal.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/format.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {

namespace {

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

}  // namespace

// ---- GPU textures ----

unsigned TexturePool::gpu_texture(TextureHandle texture) {
    return draw_texture(m_entries[texture - 1], true);
}

std::pair<unsigned, unsigned> TexturePool::prepare_draw_texture(TextureHandle texture) {
    Entry& entry = m_entries[texture - 1];
    const unsigned name = draw_texture(entry, false);

    // A texture drawn from blocks reports its level count.
    if (name == entry.texture.id() && entry.gpu_blocks) {
        return {name, static_cast<unsigned>(block_levels(*entry.blocks, entry.mipmaps))};
    }

    // A drawn picture's texture has the picture's size, and its chain is the picture's.
    const Rgba8Image& still =
        entry.sharp != nullptr && !entry.picture_later ? *entry.sharp : entry.image;
    const auto& image =
        name == entry.texture.id()
            ? still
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

unsigned TexturePool::draw_texture(Entry& e, bool used) {
    // A draw that uses the texture marks it used this frame.
    if (used) {
        e.last_used = m_frame;
    }

    // The first use of a texture prepare() did not make: it is made now, inside the frame.
    if (e.texture.id() == 0) {
        create_gpu(e);
        release_picture(e);
    }

    // A still texture is its one GPU texture.
    if (e.animation == nullptr) {
        return e.texture.id();
    }

    // An animation's clock starts at its first draw.
    if (!e.animation_started) {
        // A texture only prepared, not drawn, does not start the clock.
        if (!used) {
            return e.texture.id();
        }

        e.animation_start = m_tick;
        e.animation_started = true;
    }

    const std::size_t frame = texture_pack::frame_at(
        *e.animation, m_tick >= e.animation_start ? m_tick - e.animation_start : 0
    );

    // The first frame is the entry's own image.
    if (frame == 0) {
        return e.texture.id();
    }

    e.frames.resize(e.animation->frames.size() - 1);
    gpu::Texture& made = e.frames[frame - 1];

    // A frame's texture is made at its first draw, as the first frame's is.
    if (made.id() == 0) {
        upload_image(e, e.animation->frames[frame], made);
    }

    return made.id();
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

    // Each texture without a GPU texture yet, as prepare() would make it.
    for (const TextureHandle texture : textures) {
        // 0 is never a texture, and one made already sends nothing.
        if (texture == 0 || m_entries[texture - 1].texture.id() != 0) {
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
        if (e.texture.id() != 0) {
            continue;
        }

        const std::size_t bytes = staged_bytes(e);

        // The batch is full: the GPU takes it before more is staged (one larger texture alone
        // is a batch of its own).
        if (batch_bytes > 0 && batch_bytes + bytes > kPrepareBatchBytes) {
            gpu::finish();
            batch_bytes = 0;
            // The GPU takes memory a phone's CPU shares: the pack's cache gives way.
            pcsx2_pack::trim();
        }

        // A new batch begins with this texture.
        if (batch_bytes == 0) {
            ++made.batches;
        }

        create_gpu(e);
        ++made.textures;

        // A pack KTX2's blocks are all its levels, as they lie on the GPU.
        if (e.gpu_blocks) {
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

void TexturePool::create_gpu(Entry& e) {
    e.texture = {};
    e.gpu_blocks = false;
    e.wrap = 0;  // a new texture repeats (set_wrap)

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
        upload_image(e, e.image, e.texture);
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
        e.gpu_blocks = !chain_missing && takes_blocks(e.blocks->format) && upload_blocks(e);

        // Blocks that failed to upload fall back to RGBA8, with a warning.
        if (!e.gpu_blocks) {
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
    if (!e.gpu_blocks) {
        upload_image(e, e.sharp != nullptr ? *e.sharp : e.image, e.texture);
    }
}

void TexturePool::release_picture(Entry& e) {
    // Kept for a picture that is not a level's, or that still waits for the GPU (picture_waits).
    if (!e.gpu_only || e.picture_gone || e.texture.id() == 0 || e.picture_later) {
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

gpu::TextureDesc TexturePool::describe(
    const Entry& e, gpu::Format format, int width, int height
) const {
    const gpu::Filter plain = e.linear ? gpu::Filter::Linear : gpu::Filter::Nearest;

    // 3D geometry's has smaller copies, sampled trilinear (add()). Any other has one level,
    // nearest or bilinear as add() said, until a draw sets its own filter.
    return {
        .width = width,
        .height = height,
        .format = format,
        .sampler =
            {.enlarged = e.mipmaps ? gpu::Filter::Linear : plain,
             .reduced = e.mipmaps ? gpu::Filter::Smooth : plain,
             .across = gpu::Wrap::Repeat,
             .down = gpu::Wrap::Repeat},
        .anisotropy = e.mipmaps ? m_anisotropy : 1.0f,
    };
}

void TexturePool::upload_image(
    const Entry& e, const Rgba8Image& image, gpu::Texture& texture
) const {
    // Its smaller copies, when it has them, are made from the first level.
    texture.make(
        describe(e, gpu::Format::Rgba8, image.width, image.height),
        std::as_bytes(std::span(image.pixels))
    );
}

bool TexturePool::upload_blocks(Entry& e) const {
    const CompressedImage& blocks = *e.blocks;
    const std::size_t count = block_levels(blocks, e.mipmaps);
    std::vector<std::span<const std::byte>> levels;

    levels.reserve(count);

    // A KTX2's chain ends where its file's does (the GPU made none of it).
    for (std::size_t level = 0; level < count; ++level) {
        levels.push_back(std::as_bytes(std::span(blocks.levels[level])));
    }

    // Refused blocks leave nothing behind: RGBA8 is used.
    if (!e.texture.make(
            describe(e, stored_format(blocks.format), blocks.width, blocks.height), levels
        )) {
        e.texture.release();
        return false;
    }

    return true;
}

void TexturePool::delete_gpu(Entry& e) {
    // The upscaled colours made for this texture are dropped with it.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->forget(e.texture.id());
    }

    e.texture.release();

    // Free every animation frame's texture too.
    for (gpu::Texture& frame : e.frames) {
        // The upscaled colours made for this frame are dropped with it.
        if (m_upscaled_texture_colours && frame.id() != 0) {
            m_upscaled_texture_colours->forget(frame.id());
        }

        frame.release();
    }
}

// The wrap of `texture`, set only when it changes: a material clamps or repeats its
// texture as the game's GS setup does, and materials share textures.
void TexturePool::set_wrap(Entry& e, unsigned texture, bool repeat_s, bool repeat_t) {
    const std::uint8_t wrap = (repeat_s ? 0 : 1) | (repeat_t ? 0 : 2);

    // An animation's frames are GPU textures of their own, each with its wrap: set every time.
    if (e.wrap == wrap && e.animation == nullptr) {
        return;
    }

    const auto mode = [](bool repeat) {
        return repeat ? gpu::Wrap::Repeat : gpu::Wrap::Clamp;
    };

    gpu::set_wrap(texture, mode(repeat_s), mode(repeat_t));
    e.wrap = wrap;
}

unsigned TexturePool::bind_wrapped(
    TextureHandle texture, unsigned unit, bool repeat_s, bool repeat_t
) {
    const unsigned drawn = gpu_texture(texture);

    gpu::use_texture(unit, drawn);
    set_wrap(m_entries[texture - 1], drawn, repeat_s, repeat_t);

    return drawn;
}

// ---- Optional colour reconstruction ----

void TexturePool::set_upscaled_texture_colours(std::unique_ptr<UpscaledTextureColours> source) {
    // The old source lets go of its GPU objects first.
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
    const unsigned source = gpu_texture(texture);
    Entry& entry = m_entries[texture - 1];
    unsigned upscaled = 0;

    // Upscaled colours are made only for a filter other than Normal, and not for fields, sharp
    // pictures or blocks.
    if (m_upscaled_texture_colours && filter != TextureFilter::Normal && !entry.field
        && !entry.sharp && !entry.drawn_blocks) {
        set_wrap(entry, source, repeat_s, repeat_t);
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
        gpu::use_texture(
            kUpscaledTextureColoursUnit, colours.upscaled ? colours.upscaled : colours.source
        );
    }

    gpu::use_texture(0, colours.source);
    set_wrap(m_entries[colours.texture - 1], colours.source, colours.repeat_s, colours.repeat_t);
    shader.set("upscaled_texture_colours_ready", colours.upscaled != 0);
}

unsigned TexturePool::bind_upscaled_texture_colours(
    TextureHandle texture, const Shader& shader, TextureFilter filter, bool repeat_s, bool repeat_t
) {
    const auto colours = prepare_texture_colours(texture, filter, repeat_s, repeat_t);

    // Cache creation uses its compute program. Restore the material before its uniforms.
    if (m_upscaled_texture_colours) {
        shader.use();
    }

    bind_texture_colours(colours, shader);

    return colours.source;
}

float TexturePool::max_anisotropy() {
    return gpu::limits().anisotropy;
}

void TexturePool::set_anisotropy(float samples) {
    samples = std::clamp(samples, 1.0f, max_anisotropy());

    // The same setting needs no change.
    if (samples == m_anisotropy) {
        return;
    }

    m_anisotropy = samples;

    // Set the new level on every mipmapped GPU texture.
    for (const Entry& e : m_entries) {
        // Only live textures with a chain and a GPU texture use anisotropy.
        if (e.live && e.mipmaps && e.texture.id() != 0) {
            gpu::set_anisotropy(e.texture.id(), m_anisotropy);
        }
    }
}

void TexturePool::release_gpu() {
    // The upscaled colours' GPU objects go first.
    if (m_upscaled_texture_colours) {
        m_upscaled_texture_colours->release();
    }

    // Free every entry's texture and those of its animation's frames; the entries stay.
    for (Entry& e : m_entries) {
        e.texture.release();

        // The frames that were drawn.
        for (gpu::Texture& frame : e.frames) {
            frame.release();
        }
    }
}

}  // namespace openrac::renderer
