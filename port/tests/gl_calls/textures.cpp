// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tests' OpenGL calls (gl_calls.h): textures and samplers.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <vector>
#include <volk.h>

#include "common/float_encoding.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/gl_calls/numbers.h"
#include "tests/gl_calls/state.h"

namespace openrac::gl {

using namespace vk::detail;
using renderer::gpu::is_blocks;
using renderer::gpu::picture_bytes;

namespace {

Texture* bound_texture(GLenum target) {
    const State& s = g->state;
    const std::size_t unit = bindings().active_unit;

    // The texture bound to the active unit for this target.
    switch (target) {
        case GL_TEXTURE_2D:
            return g->textures.find(s.unit_2d[unit]);
        case GL_TEXTURE_BUFFER:
            return g->textures.find(s.unit_buffer[unit]);
        case GL_TEXTURE_2D_ARRAY:
            return g->textures.find(s.unit_array[unit]);
        default:
            return nullptr;
    }
}

VkSamplerAddressMode wrap_of(GLenum wrap) {
    // Anything unknown repeats.
    switch (wrap) {
        case GL_CLAMP_TO_EDGE:
            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case kGlMirroredRepeat:
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default:
            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

void set_param(SamplerParams& p, int* base, int* max, GLenum name, float value) {
    const GLenum e = static_cast<GLenum>(value);

    // Store the sampler parameter GL names; a parameter the renderer does not use is dropped.
    switch (name) {
        case GL_TEXTURE_MIN_FILTER:
            p.min = e == GL_NEAREST || e == GL_NEAREST_MIPMAP_NEAREST || e == kGlNearestMipmapLinear
                        ? VK_FILTER_NEAREST
                        : VK_FILTER_LINEAR;
            p.mipmapped = e != GL_NEAREST && e != GL_LINEAR;
            p.mip = e == GL_LINEAR_MIPMAP_LINEAR || e == kGlNearestMipmapLinear
                        ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                        : VK_SAMPLER_MIPMAP_MODE_NEAREST;
            break;
        case GL_TEXTURE_MAG_FILTER:
            p.mag = e == GL_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
            break;
        case GL_TEXTURE_WRAP_S:
            p.across = wrap_of(e);
            break;
        case GL_TEXTURE_WRAP_T:
            p.down = wrap_of(e);
            break;
        case GL_TEXTURE_MAX_ANISOTROPY:
            p.anisotropy = value;
            break;
        case GL_TEXTURE_BASE_LEVEL:
            // Sampler objects have no level range, so they pass no place for it.
            if (base != nullptr) {
                *base = static_cast<int>(value);
            }

            break;
        case GL_TEXTURE_MAX_LEVEL:
            // Sampler objects have no level range, so they pass no place for it.
            if (max != nullptr) {
                *max = static_cast<int>(value);
            }

            break;
        default:
            break;
    }
}

// Returns the bytes of a pixel given as `format` and `type`.
std::size_t pixel_bytes(GLenum format, GLenum type) {
    // Types that hold a whole pixel.
    if (type == GL_UNSIGNED_INT_10F_11F_11F_REV || type == GL_UNSIGNED_INT_24_8) {
        return 4;
    }

    const std::size_t channel =
        type == GL_FLOAT ? 4 : (type == GL_HALF_FLOAT || type == GL_UNSIGNED_SHORT ? 2 : 1);

    // The channels of the format.
    switch (format) {
        case GL_RGBA:
            return 4 * channel;
        case GL_RGB:
            return 3 * channel;
        case GL_RG:
            return 2 * channel;
        default:
            return channel;
    }
}

// The pixels a call gives: their size, what they are, and where.
struct GivenPixels {
    int width = 0;
    int height = 0;
    GLenum format = 0;
    GLenum type = 0;
    const void* pixels = nullptr;
};

// Writes the RGBA floats at `from` to `to` as a pixel of `format`.
void pack_floats(renderer::gpu::Format format, const std::byte* from, std::byte* to) {
    using float_encoding::pack_small_float;
    std::array<float, 4> rgba{};

    std::memcpy(rgba.data(), from, sizeof rgba);

    // Red and green have 6 mantissa bits, blue 5.
    if (format == renderer::gpu::Format::Rgb11Float) {
        const std::uint32_t packed = pack_small_float(rgba[0], 6, false)
                                     | pack_small_float(rgba[1], 6, false) << 11
                                     | pack_small_float(rgba[2], 5, false) << 22;

        std::memcpy(to, &packed, sizeof packed);
        return;
    }

    // Half floats; any other format has as many whole floats as fit in it.
    if (format == renderer::gpu::Format::Rgba16Float) {
        std::array<std::uint16_t, 4> packed{};

        std::ranges::transform(rgba, packed.begin(), [](float value) {
            return static_cast<std::uint16_t>(pack_small_float(value, 10, true));
        });
        std::memcpy(to, packed.data(), sizeof packed);
        return;
    }

    std::memcpy(to, rgba.data(), renderer::gpu::picture_bytes(format, 1, 1));
}

// Returns `given` as the backend takes the pixels of a texture of `format`, in `room` when they are
// not so already: each pixel as the format keeps it, and no bytes between the rows. glPixelStorei
// says how the rows given lie.
LevelPixels as_kept(
    renderer::gpu::Format format, const GivenPixels& given, std::vector<std::byte>& room
) {
    LevelPixels kept{given.width, given.height, given.pixels};

    // Nothing to change.
    if (given.pixels == nullptr) {
        return kept;
    }

    const std::size_t from_pixel = pixel_bytes(given.format, given.type);
    const std::size_t to_pixel = renderer::gpu::picture_bytes(format, 1, 1);
    const auto width = static_cast<std::size_t>(given.width);
    const auto height = static_cast<std::size_t>(given.height);
    const int row_length = bindings().unpack_row_length;
    const auto align = static_cast<std::size_t>(std::max(bindings().unpack_alignment, 1));
    const std::size_t row = (row_length > 0 ? static_cast<std::size_t>(row_length) : width);
    const std::size_t pitch = (row * from_pixel + align - 1) / align * align;

    const auto* const from = static_cast<const std::byte*>(given.pixels);

    room.assign(width * height * to_pixel, std::byte{0xFF});

    // Each row, without what lies between it and the next.
    for (std::size_t y = 0; y < height; ++y) {
        // Each pixel of it.
        for (std::size_t x = 0; x < width; ++x) {
            const std::byte* const pixel = from + pitch * y + from_pixel * x;
            std::byte* const to = room.data() + (width * y + x) * to_pixel;

            // Floats are packed; three bytes leave the fourth, the alpha, whole.
            if (given.format == GL_RGBA && given.type == GL_FLOAT) {
                pack_floats(format, pixel, to);
            } else {
                std::memcpy(to, pixel, std::min(from_pixel, to_pixel));
            }
        }
    }

    kept.pixels = room.data();

    return kept;
}

}  // namespace

void glActiveTexture(GLenum unit) {
    bindings().active_unit = std::min<GLuint>(unit - GL_TEXTURE0, kUnits - 1);
}

void glBindSampler(GLuint unit, GLuint sampler) {
    ++draw_state_changes.state;

    // A unit past the unit count is ignored.
    if (unit < kUnits) {
        g->state.unit_sampler[unit] = sampler;
    }
}

void glBindTexture(GLenum target, GLuint name) {
    // The backend's word for each target.
    switch (target) {
        case GL_TEXTURE_2D:
            bind_texture_at(bindings().active_unit, vk::SamplerKind::Texture2D, name);
            break;
        case GL_TEXTURE_BUFFER:
            bind_texture_at(bindings().active_unit, vk::SamplerKind::Buffer, name);
            break;
        case GL_TEXTURE_2D_ARRAY:
            bind_texture_at(bindings().active_unit, vk::SamplerKind::Texture2DArray, name);
            break;
        default:
            break;
    }
}

// Allocates compressed colour textures: probe atlases (one level) and texture pack pictures
// (level 0 first, then each smaller level of its chain, as GL takes them).
// NOLINTNEXTLINE(readability-function-size): glCompressedTexImage2D, GL's own parameter list
void glCompressedTexImage2D(
    GLenum target,
    GLint level,
    GLenum internal,
    GLsizei width,
    GLsizei height,
    GLint border,
    GLsizei size,
    const void* pixels
) {
    ++draw_state_changes.state;

    Texture* texture = bound_texture(target);
    const auto format = gl::format_of(internal);

    // The texture, level, border and byte count must all describe one compressed image.
    if (!texture || !format || !is_blocks(*format) || level < 0 || border != 0 || width <= 0
        || height <= 0 || size < 0 || !image_extent_valid(width, height)
        || static_cast<std::size_t>(size) != picture_bytes(*format, width, height)) {
        refuse(image_extent_valid(width, height) ? Refusal::Format : Refusal::Size);
        return;
    }

    define_block_level(*texture, level, *format, {width, height, pixels});
}

// Copies whole compressed block rows directly from the baked file into the resident atlas.
// NOLINTNEXTLINE(readability-function-size): glCompressedTexSubImage2D, GL's own parameter list
void glCompressedTexSubImage2D(
    GLenum target,
    GLint level,
    GLint x,
    GLint y,
    GLsizei width,
    GLsizei height,
    GLenum internal,
    GLsizei size,
    const void* pixels
) {
    ++draw_state_changes.state;

    const Texture* texture = bound_texture(target);
    const auto format = gl::format_of(internal);
    const int side = format == renderer::gpu::Format::Astc8 ? 8 : 4;

    // Only level 0 of a BPTC or ASTC atlas, at whole blocks inside the image, with the exact byte
    // count.
    if (!texture || !texture->image || !pixels || level != 0 || format != texture->format
        || (internal != GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT
            && internal != GL_COMPRESSED_RGBA_ASTC_8x8_KHR
            && internal != GL_COMPRESSED_RGBA_ASTC_4x4_KHR)
        || x < 0 || y < 0 || width <= 0 || height <= 0 || size < 0 || x % side || y % side
        || x > texture->image->width || width > texture->image->width - x
        || y > texture->image->height || height > texture->image->height - y
        || (width % side && x + width != texture->image->width)
        || (height % side && y + height != texture->image->height)
        || static_cast<std::size_t>(size) != picture_bytes(*format, width, height)) {
        refuse(Refusal::Format);
        return;
    }

    const auto staged = stage_compressed_pixels(pixels, static_cast<VkDeviceSize>(size));

    // Nothing was staged, so there is nothing to copy.
    if (!staged.data) {
        return;
    }

    upload_level(*texture->image, staged, 0, {x, y, width, height});
    g->submission.texture_upload_bytes += static_cast<std::uint64_t>(size);
}

// NOLINTNEXTLINE(readability-function-size): glCopyTexSubImage2D, GL's own parameter list
void glCopyTexSubImage2D(
    GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h
) {
    ++draw_state_changes.state;

    // Nothing is copied without a texture.
    if (const Texture* texture = bound_texture(target)) {
        copy_to_level(g->state.read_framebuffer, *texture, {level, {x, y}, {xoff, yoff}, {w, h}});
    }
}

void glDeleteSamplers(GLsizei n, const GLuint* names) {
    ++draw_state_changes.state;

    // Delete each named sampler object.
    for (GLsizei i = 0; i < n; ++i) {
        g->samplers.erase(names[i]);
    }
}

void glDeleteTextures(GLsizei n, const GLuint* names) {
    ++draw_state_changes.state;

    // Delete each named texture.
    for (GLsizei i = 0; i < n; ++i) {
        drop_texture(names[i]);
    }
}

void glGenSamplers(GLsizei n, GLuint* names) {
    ++draw_state_changes.state;

    // Each name is a new sampler object.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->samplers.add();
    }
}

void glGenTextures(GLsizei n, GLuint* names) {
    // Each name is a new, empty texture.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->textures.add();
        // GL's first way to read one: its nearest pixels, and two of its smaller copies.
        g->textures.find(names[i])
            ->params = {.mipmapped = true, .mip = VK_SAMPLER_MIPMAP_MODE_LINEAR};
    }
}

void glGenerateMipmap(GLenum target) {
    ++draw_state_changes.state;

    // With no texture bound the call does nothing.
    if (Texture* t = bound_texture(target)) {
        make_chain(*t);
    }
}

void glPixelStorei(GLenum name, GLint value) {
    // The pixel store parameters the renderer reads; others are ignored.
    switch (name) {
        case GL_UNPACK_ALIGNMENT:
            bindings().unpack_alignment = value;
            break;
        case GL_PACK_ALIGNMENT:
            bindings().pack_alignment = value;
            break;
        case kGlUnpackRowLength:
            bindings().unpack_row_length = value;
            break;
        default:
            break;
    }
}

void glSamplerParameteri(GLuint sampler, GLenum name, GLint value) {
    ++draw_state_changes.state;

    // A name that is no sampler object is ignored.
    if (SamplerParams* p = g->samplers.find(sampler)) {
        set_param(*p, nullptr, nullptr, name, static_cast<float>(value));
    }
}

void glTexBuffer(GLenum target, GLenum format, GLuint buffer) {
    ++draw_state_changes.state;

    // With no texture bound the call does nothing.
    if (Texture* t = bound_texture(target)) {
        t->buffer = buffer;
        t->buffer_format =
            vk::detail::format_of(gl::format_of(format).value_or(renderer::gpu::Format::R32Whole))
                .vk;
    }
}

// NOLINTNEXTLINE(readability-function-size): glTexImage2D, GL's own parameter list
void glTexImage2D(
    GLenum target,
    GLint level,
    GLint internal,
    GLsizei w,
    GLsizei h,
    GLint,
    GLenum format,
    GLenum type,
    const void* pixels
) {
    ++draw_state_changes.state;

    Texture* t = bound_texture(target);

    // No texture is bound, or the size or level is impossible; GL leaves this as it is.
    if (t == nullptr || w <= 0 || h <= 0 || level < 0) {
        return;
    }

    const auto kept = gl::format_of(static_cast<GLenum>(internal));

    // The renderer has no such format.
    if (!kept) {
        refuse(Refusal::Format);
        return;
    }

    std::vector<std::byte> room;

    define_level(*t, level, *kept, as_kept(*kept, {w, h, format, type, pixels}, room));
}

void glTexParameteri(GLenum target, GLenum name, GLint value) {
    Texture* t = bound_texture(target);

    // With no texture bound the call does nothing.
    if (t == nullptr) {
        return;
    }

    const auto before = std::tuple{t->params, t->base_level, t->max_level};

    set_param(t->params, &t->base_level, &t->max_level, name, static_cast<float>(value));

    // The next draw looks its textures up again, whichever this is.
    if (before != std::tuple{t->params, t->base_level, t->max_level}) {
        ++draw_state_changes.textures;
    }
}

// NOLINTNEXTLINE(readability-function-size): glTexSubImage2D, GL's own parameter list
void glTexSubImage2D(
    GLenum target,
    GLint level,
    GLint x,
    GLint y,
    GLsizei w,
    GLsizei h,
    GLenum format,
    GLenum type,
    const void* pixels
) {
    ++draw_state_changes.state;

    // With no texture bound the call does nothing.
    if (const Texture* t = bound_texture(target)) {
        std::vector<std::byte> room;

        update_level(*t, level, {x, y}, as_kept(t->format, {w, h, format, type, pixels}, room));
    }
}

}  // namespace openrac::gl
